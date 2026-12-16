#include "web0/client/window.h"

#include <stdint.h>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/functional/callback_forward.h"
#include "base/logging.h"
#include "base/memory/ptr_util.h"
#include "base/memory/weak_ptr.h"
#include "base/strings/escape.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/single_thread_task_runner.h"
#include "build/buildflag.h"
#include "content/public/browser/host_zoom_map.h"
#include "content/public/browser/media_capture_devices.h"
#include "content/public/browser/media_stream_request.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/navigation_entry.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/render_view_host.h"
#include "content/public/browser/render_widget_host.h"
#include "content/public/browser/web_contents.h"
#include "net/base/net_errors.h"
#include "third_party/blink/public/common/page/page_zoom.h"
#include "third_party/blink/public/common/permissions/permission_utils.h"
#include "third_party/blink/public/mojom/input/pointer_lock_result.mojom.h"
#include "third_party/blink/public/mojom/mediastream/media_stream.mojom.h"
#include "third_party/blink/public/mojom/window_features/window_features.mojom.h"
#include "third_party/skia/include/core/SkColor.h"
#include "ui/base/mojom/window_show_state.mojom.h"
#include "ui/base/page_transition_types.h"
#include "url/origin.h"
#include "web0/client/browser_main_parts.h"
#include "web0/client/config.h"
#include "web0/client/lifecycle.h"
#include "web0/client/policy.h"
#include "web0/client/security.h"
#include "web0/client/window_mgr.h"
#include "web0/plugin/host_service.h"
#include "web0/platform/native_window.h"
#include "web0/web0_buildflags.h"

namespace web0 {

namespace {

// A zoom factor within this of a preset counts as that preset: the way up
// and back down ends where it started.
constexpr double kZoomEpsilon = 0.01;

// The device a page asked for by its id where there is one, else the first
// there is. Nothing where there is none.
const blink::MediaStreamDevice* DeviceByIdOrFirst(
    const blink::MediaStreamDevices& device_li,
    const std::vector<std::string>& id_li) {
  if (device_li.empty()) {
    return nullptr;
  }
  if (!id_li.empty()) {
    const auto at = std::ranges::find(device_li, id_li.front(),
                                      &blink::MediaStreamDevice::id);
    if (at != device_li.end()) {
      return &*at;
    }
  }
  return &device_li.front();
}

// Whether a stream of `type` is a device of its own, the microphone or the
// camera, or is none asked for.
bool IsDevice(blink::mojom::MediaStreamType type) {
  return type == blink::mojom::MediaStreamType::NO_SERVICE ||
         type == blink::mojom::MediaStreamType::DEVICE_AUDIO_CAPTURE ||
         type == blink::mojom::MediaStreamType::DEVICE_VIDEO_CAPTURE;
}

// The level of a message of the console as the page writes it.
std::string_view LevelOf(blink::mojom::ConsoleMessageLevel level) {
  switch (level) {
    case blink::mojom::ConsoleMessageLevel::kVerbose:
      return "debug";
    case blink::mojom::ConsoleMessageLevel::kInfo:
      return "info";
    case blink::mojom::ConsoleMessageLevel::kWarning:
      return "warning";
    case blink::mojom::ConsoleMessageLevel::kError:
      return "error";
  }
}

// How the page of a load that did not come names what was asked for: the
// host of a URL, else the last of the path.
std::string LabelOf(const GURL& url) {
  if (url.has_host()) {
    return std::string(url.host());
  }
  const std::string name =
      base::FilePath::FromUTF8Unsafe(url.ExtractFileName()).MaybeAsASCII();
  return name.empty() ? url.possibly_invalid_spec() : name;
}

// The page of a load that did not come: `url` is what was asked for, and
// `reason` says why it did not. The link asks for it again.
GURL ErrorPage(const GURL& url, const std::string& reason) {
  const std::string link = base::EscapeForHTML(url.possibly_invalid_spec());
  const std::string html =
      "<!doctype html><meta charset=utf-8><title>" +
      base::EscapeForHTML(LabelOf(url) + " did not load") +
      "</title><body style=\"font:15px -apple-system,sans-serif;margin:48px;"
      "color:#333\"><h1 style=\"font-size:18px;font-weight:600\">This page "
      "did not load.</h1><p style=\"font:13px ui-monospace,monospace;"
      "color:#666\">" +
      link + "</p><p>" + base::EscapeForHTML(reason) + "</p><p><a href=\"" +
      link + "\">Try again</a></p>";
  return GURL("data:text/html;charset=utf-8," +
              base::EscapeUrlEncodedData(html, false));
}

// Asks for the error page of a load that did not come, on a later turn of the
// loop: not under the navigation that ended.
void LoadErrorPage(base::WeakPtr<content::WebContents> contents,
                   GURL page,
                   bool replace_current_entry) {
  if (!contents) {
    return;
  }
  content::NavigationController::LoadURLParams load(std::move(page));
  load.transition_type = ui::PAGE_TRANSITION_AUTO_TOPLEVEL;
  load.should_replace_current_entry = replace_current_entry;
  contents->GetController().LoadURLWithParams(load);
}

}  // namespace

// static
std::unique_ptr<Window> Window::Create(WindowManager* manager,
                                       int64_t id,
                                       WindowTrust trust,
                                       CapSet cap,
                                       content::BrowserContext* profile,
                                       const NativeWindowOptions& opt,
                                       NavPolicy nav) {
  content::WebContents::CreateParams create(profile);
  return base::WrapUnique(
      new Window(manager, id, trust, cap, content::WebContents::Create(create),
                 opt, nav));
}

void Window::LoadUrl(const GURL& url) {
  if (url.is_empty()) {
    return;
  }
  content::NavigationController::LoadURLParams load(url);
  load.transition_type = ui::PAGE_TRANSITION_TYPED;
  contents_->GetController().LoadURLWithParams(load);
}

void Window::SendHostMessage(HostMessage message) {
  // A window without `msg:host` has no channel of the startup script.
  static const std::optional<CapSet> msg_host = CapOfName("msg:host");
  if (!msg_host || !HasCap(cap_, *msg_host)) {
    LOG(WARNING) << "web0: the window " << id_
                 << " has no msg:host for a message of the startup script";
    return;
  }
  content::RenderFrameHost* frame = contents_->GetPrimaryMainFrame();
  if (!frame->IsRenderFrameLive() ||
      !frame->IsInLifecycleState(
          content::RenderFrameHost::LifecycleState::kActive)) {
    // A frame that has not committed has no context of the plugin yet: the
    // message has nowhere to land (1303).
    LOG(WARNING) << "web0: the page of window " << id_
                 << " has no frame for a message";
    return;
  }
  // The page whose main frame is this one takes the bytes on the thread of
  // its own context (2002): the token is the one the registration of the
  // context carries, and the service posts the delivery to its sequence.
  const blink::LocalFrameToken token = frame->GetFrameToken();
  HostService::Get().DeliverToPage(token.value().GetHighForSerialization(),
                                   token.value().GetLowForSerialization(),
                                   std::move(message));
}

// static
std::unique_ptr<Window> Window::Adopt(
    WindowManager* manager,
    int64_t id,
    WindowTrust trust,
    CapSet cap,
    std::unique_ptr<content::WebContents> contents,
    const NativeWindowOptions& opt,
    NavPolicy nav) {
  return base::WrapUnique(new Window(manager, id, trust, cap,
                                     std::move(contents), opt, nav));
}

Window::Window(WindowManager* manager,
               int64_t id,
               WindowTrust trust,
               CapSet cap,
               std::unique_ptr<content::WebContents> contents,
               const NativeWindowOptions& opt,
               NavPolicy nav)
    : WebContentsObserver(contents.get()),
      contents_(std::move(contents)),
      manager_(manager),
      id_(id),
      trust_(trust),
      cap_(cap),
      nav_(nav),
      on_top_(opt.on_top),
      min_size_(opt.min_size),
      max_size_(opt.max_size),
      is_fullscreen_(opt.fullscreen),
      transparent_(opt.transparent),
      background_have_(opt.background_have),
      background_(opt.background) {
  contents_->SetDelegate(this);
  // The title the ask wrote, else the name of the client, until the page has
  // one of its own (1303).
  title_ = opt.title_have && !opt.title.empty()
               ? opt.title
               : base::UTF8ToUTF16(ClientName());
  native_ = NativeWindow::Create(contents_->GetNativeView(), opt, title_, this);
  ApplyBackground();
}

Window::~Window() {
  // What is up on the window goes first: it would answer to a page that is
  // about to be gone, on a window that is.
  if (file_dialog_) {
    file_dialog_->Cancel();
  }
  // The native window goes next: it is what shows the page.
  native_.reset();
  contents_->SetDelegate(nullptr);
  contents_.reset();
}

void Window::ApplyBackground() {
  // The page paints on the desktop where the window shows through: a
  // transparent shape, or a color whose alpha is not the full one.
  const bool show_through =
      transparent_ || (background_have_ && (background_ & 0xff) != 0xff);
  contents_->SetPageBaseBackgroundColor(
      show_through ? std::optional<SkColor>(SK_ColorTRANSPARENT)
                   : std::nullopt);
  // The window under the page keeps the color the ask wrote: a shape change
  // that turns the transparency off must not replace it with the system's.
  if (!transparent_ && background_have_) {
    SetBackgroundColor(background_);
  }
}

void Window::Close() {
  // WindowClosed() follows from inside, under the call of the native close.
  // The manager drops this window on a later turn of the loop, not under it.
  closing_ = true;
  native_->Close();
}

void Window::SetFullscreen(bool fullscreen) {
  if (is_fullscreen_ == fullscreen) {
    return;
  }
  is_fullscreen_ = fullscreen;
  native_->SetFullscreen(fullscreen);
  // The page hears what the screen is now, as in content_shell. A frame that
  // is gone has nothing to tell: the window server still holds the shape.
  content::RenderFrameHost* frame = contents_->GetPrimaryMainFrame();
  if (!frame) {
    return;
  }
  content::RenderViewHost* view = frame->GetRenderViewHost();
  if (!view) {
    return;
  }
  content::RenderWidgetHost* widget = view->GetWidget();
  if (widget) {
    widget->SynchronizeVisualProperties();
  }
}

void Window::MoveTo(const gfx::Point& origin) {
  native_->MoveTo(origin);
}

void Window::SetContentBounds(const gfx::Rect& bounds) {
  native_->SetContentBoundsInScreen(bounds);
}

void Window::Show() {
  native_->Show();
}

void Window::Hide() {
  native_->Hide();
}

void Window::SetShape(uint32_t shape, uint32_t shape_have) {
  const auto wrote = [shape_have](uint32_t bit) {
    return (shape_have & bit) != 0;
  };
  const auto set = [shape](uint32_t bit) { return (shape & bit) != 0; };
  // The decoration has two spellings: frameless, and its opposite. A caller
  // that writes both has to agree, which the parse of the ask refused
  // otherwise (1303).
  if (wrote(WEB0_PL_SHAPE_FRAMELESS)) {
    native_->SetDecorated(!set(WEB0_PL_SHAPE_FRAMELESS));
  }
  if (wrote(WEB0_PL_SHAPE_DECORATED)) {
    native_->SetDecorated(set(WEB0_PL_SHAPE_DECORATED));
  }
  if (wrote(WEB0_PL_SHAPE_TRANSPARENT)) {
    // The page paints on what the window shows through: the base background
    // of the page follows the shape, and the renderer lays it out again.
    transparent_ = set(WEB0_PL_SHAPE_TRANSPARENT);
    native_->SetTransparent(transparent_);
    ApplyBackground();
    if (content::RenderFrameHost* frame = contents_->GetPrimaryMainFrame()) {
      if (content::RenderViewHost* view = frame->GetRenderViewHost()) {
        if (content::RenderWidgetHost* widget = view->GetWidget()) {
          widget->SynchronizeVisualProperties();
        }
      }
    }
  }
  if (wrote(WEB0_PL_SHAPE_ON_TOP)) {
    on_top_ = set(WEB0_PL_SHAPE_ON_TOP);
    native_->SetOnTop(on_top_);
  }
  if (wrote(WEB0_PL_SHAPE_RESIZABLE)) {
    native_->SetResizable(set(WEB0_PL_SHAPE_RESIZABLE));
  }
  if (wrote(WEB0_PL_SHAPE_ACCEPT_EVENTS)) {
    native_->SetAcceptEvents(set(WEB0_PL_SHAPE_ACCEPT_EVENTS));
  }
  if (wrote(WEB0_PL_SHAPE_FORWARD_MOUSE)) {
    native_->SetForwardMouse(set(WEB0_PL_SHAPE_FORWARD_MOUSE));
  }
  if (wrote(WEB0_PL_SHAPE_FOCUSABLE)) {
    native_->SetFocusable(set(WEB0_PL_SHAPE_FOCUSABLE));
  }
  if (wrote(WEB0_PL_SHAPE_FULLSCREEN)) {
    SetFullscreen(set(WEB0_PL_SHAPE_FULLSCREEN));
  }
}

void Window::SetBackgroundColor(uint32_t background) {
  native_->SetBackgroundColor(background);
}

void Window::Focus() {
  native_->Focus();
}

void Window::Minimize() {
  native_->Minimize();
}

void Window::Maximize() {
  native_->Maximize();
}

void Window::Restore() {
  native_->Restore();
}

void Window::SetTitle(const std::u16string& title) {
  if (title == title_) {
    return;
  }
  title_ = title;
  native_->SetTitle(title);
  // The page hears the text the caller wrote, as it hears the one its own
  // document set (1303).
  TellEvent(WindowEventKind::kTitle, title);
}

bool Window::StartDrag() {
  native_->StartDrag();
  return true;
}

void Window::SetIgnoreMouse(bool ignore, bool forward) {
  native_->SetIgnoreMouse(ignore, forward);
}

gfx::Rect Window::content_bounds() const {
  return native_->GetContentBoundsInScreen();
}

NativeWindowState Window::state() const {
  return native_->GetState();
}

bool Window::is_focused() const {
  return native_->IsFocused();
}

void Window::SetContentsBounds(content::WebContents* /* source */,
                               const gfx::Rect& bounds) {
  // The Window Management API and `window.moveTo`/`resizeTo` come here
  // without asking `CanUseWindowingControls`: the capability is checked
  // again, and the size is kept in the range of the window, so that a page
  // cannot make it unbounded (1602). The origin is the page's to name.
  if (!PageMayAct(contents_->GetPrimaryMainFrame(), CapOf(WindowAction::kWrite))) {
    return;
  }
  gfx::Rect clamped = bounds;
  const gfx::Size size =
      ClampWindowSize(bounds.size(), min_size_, max_size_);
  clamped.set_size(size);
  // The write lands through the manager, where the writes of the plugin
  // calls and of the page take turns in the order they were made (1302,
  // 1303): one window, one queue.
  manager_->SetBounds(id_, clamped);
}

std::optional<gfx::Rect> Window::GetWindowBoundsInScreen() {
  return native_->GetWindowBoundsInScreen();
}

ui::mojom::WindowShowState Window::GetWindowShowState() const {
  switch (native_->GetState()) {
    case NativeWindowState::kNormal:
      return ui::mojom::WindowShowState::kNormal;
    case NativeWindowState::kMinimized:
      return ui::mojom::WindowShowState::kMinimized;
    case NativeWindowState::kMaximized:
      return ui::mojom::WindowShowState::kMaximized;
    case NativeWindowState::kFullscreen:
      return ui::mojom::WindowShowState::kFullscreen;
  }
}

bool Window::GetIsAlwaysOnTopPopup() {
  return on_top_;
}

bool Window::CanUseWindowingControls(
    content::RenderFrameHost* requesting_frame) {
  // The page of an application window may move and size its own window as
  // far as `win:write` reaches; the page of a web window has no window
  // capability at all (1602). Only the top document of a trusted origin
  // speaks for the window; a frame inside it does not.
  return PageMayAct(requesting_frame, CapOf(WindowAction::kWrite));
}

bool Window::PageMayAct(content::RenderFrameHost* frame,
                        const std::optional<CapSet>& need) const {
  return trust_ == WindowTrust::kApp && need && HasCap(cap_, *need) && frame &&
         frame == contents_->GetPrimaryMainFrame() &&
         IsTrustedOrigin(frame->GetLastCommittedOrigin());
}

void Window::MinimizeFromWebAPI() {
  native_->Minimize();
}

void Window::MaximizeFromWebAPI() {
  native_->Maximize();
}

void Window::RestoreFromWebAPI() {
  native_->Restore();
}

void Window::SetResizableFromWebAPI(bool resizable) {
  native_->SetResizable(resizable);
}

content::WebContents* Window::AddNewContents(
    content::WebContents* /* source */,
    std::unique_ptr<content::WebContents> new_contents,
    const GURL& /* target_url */,
    ui::mojom::WindowOpenDisposition /* disposition */,
    const blink::mojom::WindowFeatures& feature,
    bool /* user_gesture */,
    bool* /* was_blocked */) {
  // A page's own window.open does not get here: IsWebContentsCreationOverridden
  // says //content makes none. What does get here is a WebContents //content
  // made for another reason (view-source); it goes in a window of its own, as
  // large as it asked to be: a side it did not name is the one of the config,
  // as //content takes 0 for a side not named. Whatever the config, it has a
  // title bar and is not fullscreen.
  // `was_blocked` is null where the page keeps its opener, and is left alone
  // where nothing is blocked.
  NativeWindowOptions opt = GetConfig().window;
  const gfx::Size ask = feature.bounds.size();
  // A side the page wrote is in its own flag: 0 is a width a page can write,
  // so the size alone does not say.
  const bool has_width = feature.has_width;
  const bool has_height = feature.has_height;
  if (has_width || has_height) {
    const gfx::Size ask_size(
        has_width ? ask.width() : opt.size.width(),
        has_height ? ask.height() : opt.size.height());
    opt.size =
        ClampWindowSize(ask_size, gfx::Size(kWindowMinWidth, kWindowMinHeight),
                        gfx::Size(kWindowMaxWidth, kWindowMaxHeight));
  }
  opt.frameless = false;
  opt.fullscreen = false;
  // A window a page made is a web window: the manager makes it ordinary
  // whatever it asked for (1301).
  Window* window =
      manager_->Adopt(std::move(new_contents), opt, WindowTrust::kWeb);
  return window ? window->web_contents() : nullptr;
}

bool Window::IsWebContentsCreationOverridden(
    content::RenderFrameHost* /* opener */,
    content::SiteInstance* /* source_site_instance */,
    content::mojom::WindowContainerType /* window_container_type */,
    const GURL& /* opener_url */,
    const std::string& /* frame_name */,
    const GURL& /* target_url */) {
  // A page never opens a window itself: //content makes none, and the page
  // gets null from window.open(). 1602 adds the routing rules, and a
  // startup script a window of its own through `new_window`.
  return true;
}

content::WebContents* Window::CreateCustomWebContents(
    content::RenderFrameHost* opener,
    content::SiteInstance* /* source_site_instance */,
    bool /* is_new_browsing_instance */,
    const GURL& /* opener_url */,
    const std::string& frame_name,
    const GURL& target_url,
    ui::mojom::WindowOpenDisposition /* disposition */,
    const blink::mojom::WindowFeatures& feature,
    const content::StoragePartitionConfig& /* partition_config */,
    content::SessionStorageNamespaceHandle* /* session_storage_namespace */) {
  // The one place where the window a page asked for is decided. The startup
  // script takes the decision over where it listens for `new_window` (1604):
  // the ask goes to it on the host thread, and its answer, or two seconds,
  // decides. Nothing is made here either way, so the page reads null from
  // its window.open, as before.
  if (AppEvents::Get().HasSubscriber(AppEventKind::kNewWindow)) {
    // The ask has no gesture of its own in this entry; whether the page
    // opened with one is what its activation says.
    BrowserMainParts::AskNewWindow(
        this, target_url, frame_name,
        opener && opener->HasTransientUserActivation(), feature.has_width,
        feature.has_height, feature.bounds.width(), feature.bounds.height());
    return nullptr;
  }
  // Nobody takes it: a page of the web goes to the browser of the system;
  // anything else is refused.
  if (target_url.SchemeIsHTTPOrHTTPS()) {
    LOG(INFO) << "web0: " << target_url.possibly_invalid_spec()
              << " goes to the browser of the system";
    if (!OpenInSystemBrowser(target_url)) {
      LOG(WARNING) << "web0: the system browser did not take "
                   << target_url.possibly_invalid_spec();
    }
  } else {
    LOG(INFO) << "web0: no window for " << target_url.possibly_invalid_spec();
  }
  return nullptr;
}

void Window::CloseContents(content::WebContents* /* source */) {
  // The page asked to close its own window.
  Close();
}

void Window::ActivateContents(content::WebContents* contents) {
  contents->Focus();
  native_->Activate();
}

bool Window::HandleKeyboardEvent(content::WebContents* /* source */,
                                 const input::NativeWebKeyboardEvent& event) {
  // The page left the key alone: it is for the menus, ⌘W and ⌘Q among them.
  return HandleUnhandledKey(event);
}

bool Window::CanDragEnter(content::WebContents* /* source */,
                          const content::DropData& /* data */,
                          blink::DragOperationsMask /* operations_allowed */) {
  // The engine asks for every drag that comes onto the page, the one a page
  // started itself among them. The feature off keeps them all off.
  return BUILDFLAG(WEB0_DRAG_DROP);
}

bool Window::ShouldSuppressDialogs(content::WebContents* /* source */) {
  // The client has no panel for the dialogs of a page: alert, confirm and
  // prompt are answered at once, and a page that wants to leave does.
  return true;
}

void Window::RunFileChooser(content::RenderFrameHost* render_frame_host,
                            scoped_refptr<content::FileSelectListener> listener,
                            const blink::mojom::FileChooserParams& params) {
#if BUILDFLAG(WEB0_FILE_DIALOG)
  // One request at a time for a window: the one before ends as cancelled.
  if (file_dialog_) {
    file_dialog_->Cancel();
  }
  file_dialog_ = FileDialog::Make();
  file_dialog_->Ask(render_frame_host, std::move(listener), params);
#else
  // The feature is off: no panel comes up for a page. The page hears that
  // nothing was chosen.
  std::ignore = render_frame_host;
  LOG(INFO) << "web0: file chooser off, " << FileChooserLine(params);
  FileDialog::Decline(std::move(listener));
#endif
}

void Window::RendererUnresponsive(
    content::WebContents* source,
    content::RenderWidgetHost* /* render_widget_host */,
    base::RepeatingClosure /* hang_monitor_restarter */) {
  // Nothing asks the user what to do: the log has it, and the subscriptions
  // of the page hear it (1303).
  LOG(WARNING) << "web0: the page does not answer: "
               << source->GetVisibleURL().possibly_invalid_spec();
  TellEvent(WindowEventKind::kUnresponsive);
}

void Window::RendererResponsive(
    content::WebContents* source,
    content::RenderWidgetHost* /* render_widget_host */) {
  LOG(INFO) << "web0: the page answers again: "
            << source->GetVisibleURL().possibly_invalid_spec();
}

void Window::RequestMediaAccessPermission(
    content::WebContents* /* web_contents */,
    const content::MediaStreamRequest& request,
    content::MediaResponseCallback callback) {
  // The policy of the config says yes or no, as for any permission: there is
  // no one to ask. The microphone and the camera are each asked for by their
  // own name, so one can be had without the other.
  const bool audio =
      request.audio_type == blink::mojom::MediaStreamType::DEVICE_AUDIO_CAPTURE;
  const bool video =
      request.video_type == blink::mojom::MediaStreamType::DEVICE_VIDEO_CAPTURE;
  // What is not a device of its own is a stream of another page or of the
  // screen: no panel says which, so the page gets none.
  if (!IsDevice(request.audio_type) || !IsDevice(request.video_type)) {
    LOG(WARNING) << "web0: a stream of another page or of the screen is not "
                    "for a page: "
                 << request.url_origin.Serialize();
    std::move(callback).Run(
        blink::mojom::StreamDevicesSet(),
        blink::mojom::MediaStreamRequestResult::PERMISSION_DENIED, nullptr);
    return;
  }
  // A frame in a fenced frame asks in vain, as for any permission.
  const content::RenderFrameHost* frame = content::RenderFrameHost::FromID(
      request.render_process_id, request.render_frame_id);
  const bool fenced = frame && frame->IsNestedWithinFencedFrame();
  if ((audio && !IsAllowed(request.url_origin,
                           blink::PermissionType::AUDIO_CAPTURE, fenced)) ||
      (video && !IsAllowed(request.url_origin,
                           blink::PermissionType::VIDEO_CAPTURE, fenced))) {
    LOG(WARNING) << "web0: the policy denies a device to "
                 << request.url_origin.Serialize();
    std::move(callback).Run(
        blink::mojom::StreamDevicesSet(),
        blink::mojom::MediaStreamRequestResult::PERMISSION_DENIED, nullptr);
    return;
  }
  // Of each kind the page asked for, the device it named where there is
  // one, else the first there is.
  blink::mojom::StreamDevicesSet device_set;
  device_set.stream_devices.emplace_back(blink::mojom::StreamDevices::New());
  blink::mojom::StreamDevices& device = *device_set.stream_devices.back();
  if (audio) {
    const blink::MediaStreamDevice* found = DeviceByIdOrFirst(
        content::MediaCaptureDevices::GetInstance()->GetAudioCaptureDevices(),
        request.requested_audio_device_ids);
    if (found) {
      device.audio_device = *found;
    }
  }
  if (video) {
    const blink::MediaStreamDevice* found = DeviceByIdOrFirst(
        content::MediaCaptureDevices::GetInstance()->GetVideoCaptureDevices(),
        request.requested_video_device_ids);
    if (found) {
      device.video_device = *found;
    }
  }
  // Nothing of what was asked for is there to give.
  if (!device.audio_device.has_value() && !device.video_device.has_value()) {
    std::move(callback).Run(blink::mojom::StreamDevicesSet(),
                            blink::mojom::MediaStreamRequestResult::NO_HARDWARE,
                            nullptr);
    return;
  }
  std::move(callback).Run(std::move(device_set),
                          blink::mojom::MediaStreamRequestResult::OK, nullptr);
}

bool Window::CheckMediaAccessPermission(
    content::RenderFrameHost* render_frame_host,
    const url::Origin& security_origin,
    blink::mojom::MediaStreamType type) {
  // The same policy as the permissions: the names of the devices are for a
  // page that may use them, the microphone's for one that may use the
  // microphone, the camera's for one that may use the camera.
  const bool video =
      type == blink::mojom::MediaStreamType::DEVICE_VIDEO_CAPTURE;
  return IsAllowed(
      security_origin,
      video ? blink::PermissionType::VIDEO_CAPTURE
            : blink::PermissionType::AUDIO_CAPTURE,
      render_frame_host && render_frame_host->IsNestedWithinFencedFrame());
}

void Window::RequestPointerLock(content::WebContents* web_contents,
                                bool /* user_gesture */,
                                bool /* last_unlocked_by_target */) {
  // Nothing asks the user: the page has the pointer.
  web_contents->GotResponseToPointerLockRequest(
      blink::mojom::PointerLockResult::kSuccess);
}

void Window::EnterFullscreenModeForTab(
    content::RenderFrameHost* requesting_frame,
    const blink::mojom::FullscreenOptions& /* opt */) {
  // Fullscreen is a shape, and the page asks for it outside the shapes of
  // `open` and `shapeSet`: the same rule holds here. A web window never goes
  // fullscreen, and a frame inside the page cannot ask for it (1602).
  if (!PageMayAct(requesting_frame, CapOf(WindowAction::kShape))) {
    LOG(WARNING) << "web0: the page may not put its window fullscreen";
    return;
  }
  SetFullscreen(true);
}

void Window::ExitFullscreenModeForTab(
    content::WebContents* /* web_contents */) {
  SetFullscreen(false);
}

bool Window::IsFullscreenForTabOrPending(
    const content::WebContents* /* web_contents */) {
  return is_fullscreen_;
}

void Window::TitleWasSet(content::NavigationEntry* entry) {
  // The title of the page, and the name of the client where it has none.
  const std::u16string title = entry ? entry->GetTitle() : std::u16string();
  const std::u16string text =
      title.empty() ? base::UTF8ToUTF16(ClientName()) : title;
  title_ = text;
  native_->SetTitle(text);
  // The subscriptions of the page hear the new text with it (1303).
  TellEvent(WindowEventKind::kTitle, text);
}

void Window::DocumentOnLoadCompletedInPrimaryMainFrame() {
  // The window is ready: it came up, and its first document finished
  // loading. A script that kept it off the screen shows it now (1303). The
  // first document of the window says it once; the ones after it are for the
  // page to know on its own.
  if (ready_sent_) {
    return;
  }
  ready_sent_ = true;
  TellEvent(WindowEventKind::kReady);
}

void Window::ReadyToCommitNavigation(content::NavigationHandle* navigation) {
  // The main frame that is about to commit names this window to the plugin
  // calls of its page (1302), and the grant of the window goes with it before
  // the renderer can run a script of the document (1603). Registering it
  // earlier would name a document that is not there; later is a race with the
  // first import.
  if (!navigation->IsInPrimaryMainFrame()) {
    return;
  }
  content::RenderFrameHost* frame = navigation->GetRenderFrameHost();
  if (!frame) {
    return;
  }
  const blink::LocalFrameToken token = frame->GetFrameToken();
  manager_->OnMainFrameReadyToCommit(
      this, token.value().GetHighForSerialization(),
      token.value().GetLowForSerialization(),
      url::Origin::Create(navigation->GetURL()));
}

void Window::DidFinishNavigation(content::NavigationHandle* navigation) {
  // The old document is gone once the main frame commits: its token and grant
  // go, and the token of the document that is there now is published again.
  // A restore from the back/forward cache comes here too (1603).
  if (navigation->IsInPrimaryMainFrame() && navigation->HasCommitted()) {
    manager_->OnMainFrameCommitted(this);
  }
  // A load that did not come: the page says so, with the link to try it
  // again. Over the blank page //content puts in the place of a load that
  // failed, else beside the page that was there. A load given up on purpose
  // did not fail, and what does not come in a frame inside the page is for
  // the page to say.
  const int error_code = navigation->GetNetErrorCode();
  if (!navigation->IsInPrimaryMainFrame() || error_code == net::OK ||
      error_code == net::ERR_ABORTED) {
    return;
  }
  const GURL url = navigation->GetURL();
  LOG(WARNING) << "web0: " << url.possibly_invalid_spec()
               << " did not load: " << net::ErrorToString(error_code);
  // The page the client shows in its place has no origin: the navigation
  // policy lets it through by this mark, and by nothing else (1602).
  error_page_ = ErrorPage(url, net::ErrorToString(error_code) + ": " +
                                   net::ErrorToShortString(error_code));
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&LoadErrorPage, contents_->GetWeakPtr(), error_page_,
                     navigation->HasCommitted()));
}

void Window::PrimaryMainFrameRenderProcessGone(base::TerminationStatus status) {
  // One process holds the client and its pages (0202): a renderer that
  // crashed takes the client with it. What comes here is a host that went
  // for a reason of its own, and the page goes to one that says so: to load
  // the same again could be what makes it go.
  if (status == base::TERMINATION_STATUS_STILL_RUNNING ||
      status == base::TERMINATION_STATUS_NORMAL_TERMINATION) {
    return;
  }
  const GURL url = contents_->GetLastCommittedURL();
  LOG(WARNING) << "web0: the renderer of " << url.possibly_invalid_spec()
               << " is gone, status " << static_cast<int>(status);
  error_page_ = ErrorPage(url, "The renderer of the page is gone (status " +
                                   base::NumberToString(
                                       static_cast<int>(status)) +
                                   ").");
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE, base::BindOnce(&LoadErrorPage, contents_->GetWeakPtr(),
                                error_page_, false));
}

void Window::OnDidAddMessageToConsole(
    content::RenderFrameHost* /* source_frame */,
    blink::mojom::ConsoleMessageLevel log_level,
    const std::u16string& message,
    int32_t line_no,
    const std::u16string& source_id,
    const std::optional<std::u16string>& /* untrusted_stack_trace */) {
  // In the test mode what the page logs is for the script that reads it.
  if (!GetConfig().test) {
    return;
  }
  printf("%s: %s (%s:%d)\n", std::string(LevelOf(log_level)).c_str(),
         base::UTF16ToUTF8(message).c_str(),
         base::UTF16ToUTF8(source_id).c_str(), line_no);
  fflush(stdout);
}

bool Window::CloseAsk() {
  // The close box, the system or the user asked for the close: the manager
  // asks the close subscribers of the page, and closes at once where none
  // of them could prevent it (1303).
  return manager_->RequestClose(id_);
}

void Window::WindowClosed() {
  // The window server has closed the window: it takes no call from here on,
  // and the manager lets it go on a later turn of the loop, not under the
  // call that closed it.
  closing_ = true;
  manager_->OnWindowClosed(this);
}

void Window::WindowLeftFullscreen() {
  // Not a fullscreen a page asked for: the window was made so, and the page
  // has nothing to leave.
  if (!is_fullscreen_) {
    return;
  }
  is_fullscreen_ = false;
  contents_->ExitFullscreen(false);
}

void Window::ZoomAsked(int step) {
  if (step == 0) {
    // The size the page was laid out for.
    content::HostZoomMap::SetZoomLevel(contents_.get(), 0);
    return;
  }
  // The next preset up from where the page is, or the next one down.
  const double now = blink::ZoomLevelToZoomFactor(
      content::HostZoomMap::GetZoomLevel(contents_.get()));
  std::optional<double> next;
  for (const double factor : blink::kPresetBrowserZoomFactors) {
    if (step > 0) {
      if (factor > now + kZoomEpsilon) {
        next = factor;
        break;
      }
    } else if (factor < now - kZoomEpsilon) {
      next = factor;
    }
  }
  if (next) {
    content::HostZoomMap::SetZoomLevel(contents_.get(),
                                       blink::ZoomFactorToZoomLevel(*next));
  }
}

void Window::WindowEvent(NativeWindowEvent event) {
  // The native window reports the focus of the first window from inside its
  // constructor, before this one has it: there is nothing to tell yet.
  if (!native_) {
    return;
  }
  manager_->OnWindowEvent(this, event);
}

void Window::TellEvent(WindowEventKind kind, const std::u16string& title) {
  // An event the native notifications did not carry: the manager publishes
  // it to the observer as any other (1303).
  manager_->OnWindowKind(this, kind, title);
}

}  // namespace web0
