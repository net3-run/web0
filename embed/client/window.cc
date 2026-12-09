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
#include "ui/base/page_transition_types.h"
#include "url/origin.h"
#include "web0/client/config.h"
#include "web0/client/policy.h"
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
std::unique_ptr<Window> Window::Create(content::BrowserContext* profile,
                                       const GURL& url,
                                       const NativeWindowOptions& opt,
                                       Observer* observer) {
  content::WebContents::CreateParams create(profile);
  std::unique_ptr<Window> window = base::WrapUnique(
      new Window(content::WebContents::Create(create), opt, observer));
  if (!url.is_empty()) {
    content::NavigationController::LoadURLParams load(url);
    load.transition_type = ui::PAGE_TRANSITION_TYPED;
    window->contents_->GetController().LoadURLWithParams(load);
  }
  return window;
}

// static
std::unique_ptr<Window> Window::Adopt(
    std::unique_ptr<content::WebContents> contents,
    const NativeWindowOptions& opt,
    Observer* observer) {
  return base::WrapUnique(new Window(std::move(contents), opt, observer));
}

Window::Window(std::unique_ptr<content::WebContents> contents,
               const NativeWindowOptions& opt,
               Observer* observer)
    : WebContentsObserver(contents.get()),
      contents_(std::move(contents)),
      observer_(observer) {
  contents_->SetDelegate(this);
  // The name of the client is the title until the page has one.
  native_ = NativeWindow::Create(contents_->GetNativeView(), opt,
                                 base::UTF8ToUTF16(GetConfig().name), this);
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

void Window::Close() {
  // WindowClosed() follows from inside, under the call of the native close.
  // The owner drops this window on a later turn of the loop, not under it.
  native_->Close();
}

void Window::SetFullscreen(bool fullscreen) {
  if (is_fullscreen_ == fullscreen) {
    return;
  }
  is_fullscreen_ = fullscreen;
  native_->SetFullscreen(fullscreen);
  // The page hears what the screen is now, as in content_shell.
  contents_->GetPrimaryMainFrame()
      ->GetRenderViewHost()
      ->GetWidget()
      ->SynchronizeVisualProperties();
}

content::WebContents* Window::AddNewContents(
    content::WebContents* /* source */,
    std::unique_ptr<content::WebContents> new_contents,
    const GURL& /* target_url */,
    ui::mojom::WindowOpenDisposition /* disposition */,
    const blink::mojom::WindowFeatures& feature,
    bool /* user_gesture */,
    bool* /* was_blocked */) {
  // The page goes in a window of its own, as large as it asked to be: a side
  // it did not name is the one of the config, as //content takes 0 for a
  // side not named. Whatever the config, it has a title bar (a page draws
  // nothing around a window it asked for) and is not fullscreen.
  // `was_blocked` is null where the page keeps its opener, and is left alone
  // where nothing is blocked.
  NativeWindowOptions opt = GetConfig().window;
  const gfx::Size ask = feature.bounds.size();
  // A side the page wrote is in its own flag: 0 is a width a page can write,
  // so the size alone does not say.
  const bool has_width = feature.has_width;
  const bool has_height = feature.has_height;
  if (has_width || has_height) {
    opt.size = gfx::Size(has_width ? ask.width() : opt.size.width(),
                         has_height ? ask.height() : opt.size.height());
    opt.size.SetToMax(gfx::Size(kWindowMinWidth, kWindowMinHeight));
    opt.size.SetToMin(gfx::Size(kWindowMaxWidth, kWindowMaxHeight));
  }
  opt.frameless = false;
  opt.fullscreen = false;
  std::unique_ptr<Window> window =
      Window::Adopt(std::move(new_contents), opt, observer_);
  content::WebContents* contents = window->contents_.get();
  observer_->WindowOpened(std::move(window));
  return contents;
}

bool Window::IsWebContentsCreationOverridden(
    content::RenderFrameHost* /* opener */,
    content::SiteInstance* /* source_site_instance */,
    content::mojom::WindowContainerType /* window_container_type */,
    const GURL& /* opener_url */,
    const std::string& /* frame_name */,
    const GURL& /* target_url */) {
  // The config says no window from a page: //content makes none, and the
  // page gets null from window.open().
  return !GetConfig().new_window;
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
  // Nothing asks the user what to do: the log has it.
  LOG(WARNING) << "web0: the page does not answer: "
               << source->GetVisibleURL().possibly_invalid_spec();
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
    content::RenderFrameHost* /* requesting_frame */,
    const blink::mojom::FullscreenOptions& /* opt */) {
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
  native_->SetTitle(title.empty() ? base::UTF8ToUTF16(GetConfig().name)
                                  : title);
}

void Window::DidFinishNavigation(content::NavigationHandle* navigation) {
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
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&LoadErrorPage, contents_->GetWeakPtr(),
                     ErrorPage(url, net::ErrorToString(error_code) + ": " +
                                        net::ErrorToShortString(error_code)),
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
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(
          &LoadErrorPage, contents_->GetWeakPtr(),
          ErrorPage(url, "The renderer of the page is gone (status " +
                             base::NumberToString(static_cast<int>(status)) +
                             ")."),
          false));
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

void Window::WindowClosed() {
  observer_->WindowClosed(this);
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

}  // namespace web0
