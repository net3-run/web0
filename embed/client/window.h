#ifndef WEB0_CLIENT_WINDOW_H_
#define WEB0_CLIENT_WINDOW_H_

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/web_contents_observer.h"
#include "ui/gfx/geometry/size.h"
#include "url/gurl.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/delivery.h"
#include "web0/client/file_dialog.h"
#include "web0/client/window_kind.h"
#include "web0/plugin/event_kind.h"
#include "web0/include/web0_plugin.h"
#include "web0/platform/native_window.h"

namespace content {
class BrowserContext;
class FileSelectListener;
class NavigationEntry;
class NavigationHandle;
class RenderFrameHost;
class RenderWidgetHost;
class SessionStorageNamespaceHandle;
class StoragePartitionConfig;
class WebContents;
struct DropData;
struct MediaStreamRequest;
}  // namespace content

namespace blink {
namespace mojom {
enum class ConsoleMessageLevel;
class FileChooserParams;
class FullscreenOptions;
enum class MediaStreamType;
class WindowFeatures;
}  // namespace mojom
}  // namespace blink

namespace input {
struct NativeWebKeyboardEvent;
}

namespace web0 {

class WindowManager;

// One page: a WebContents in a native window. The window manager owns it;
// the page asks for a window and the manager decides what that comes to.
class Window : public content::WebContentsDelegate,
               public content::WebContentsObserver,
               public NativeWindow::Observer {
 public:
  // A window on the screen, before anything is loaded: the manager puts it
  // in its table and then asks for the first page, so that the navigation
  // policy already finds the window (1602).
  static std::unique_ptr<Window> Create(WindowManager* manager,
                                        int64_t id,
                                        WindowTrust trust,
                                        CapSet cap,
                                        content::BrowserContext* profile,
                                        const NativeWindowOptions& opt,
                                        NavPolicy nav = NavPolicy::kExternal);

  // A window on the screen around a WebContents that //content made: a page
  // asked for a new window. What it loads is //content's to start.
  static std::unique_ptr<Window> Adopt(
      WindowManager* manager,
      int64_t id,
      WindowTrust trust,
      CapSet cap,
      std::unique_ptr<content::WebContents> contents,
      const NativeWindowOptions& opt,
      NavPolicy nav = NavPolicy::kExternal);

  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  ~Window() override;

  int64_t id() const { return id_; }
  uint32_t generation() const { return generation_; }
  WindowTrust trust() const { return trust_; }
  // What a caller with this window in hand may do with it (1602).
  CapSet cap() const { return cap_; }
  // Where a top level navigation that leaves the trusted origins goes.
  NavPolicy nav() const { return nav_; }
  // The least and the most content size of the window, as the ask or the
  // config named them (1303).
  gfx::Size min_size() const { return min_size_; }
  gfx::Size max_size() const { return max_size_; }
  content::WebContents* web_contents() const { return contents_.get(); }
  // The native window, where another window of the client has to name this
  // one to the platform: the parent of a new window, among others (1303).
  NativeWindow* native() { return native_.get(); }
  // The content area and the state, as the UI thread has them now.
  gfx::Rect content_bounds() const;
  NativeWindowState state() const;
  bool is_on_top() const { return on_top_; }
  bool is_focused() const;
  // The text of the title bar, as the window has it now (1303).
  const std::u16string& title() const { return title_; }
  // The page the client shows in place of a load that did not come. It has
  // no origin, so the navigation policy lets it through by this URL alone.
  const GURL& error_page() const { return error_page_; }

  // Loads `url` in the page of the window.
  void LoadUrl(const GURL& url);

  // Delivers one message of the startup script to the page (1303, 2002),
  // where the window holds `msg:host` and its frame is live and active: the
  // page whose main frame is this one takes the bytes on the thread of its
  // own context, and no script of the client runs in it. The message moves
  // in, stores included.
  void SendHostMessage(HostMessage message);

  // Closes the window; the manager hears of it after. A write of the content
  // area that is queued behind the close answers no window (1302).
  void Close();
  bool is_closing() const { return closing_; }

  // The content origin, in screen points, and the mouse that goes below.
  void MoveTo(const gfx::Point& origin);
  void SetContentBounds(const gfx::Rect& bounds);
  bool StartDrag();
  void SetIgnoreMouse(bool ignore, bool forward);
  // The color the window shows under the page, packed 0xRRGGBBAA (1303).
  void SetBackgroundColor(uint32_t background);

  // Shows the window again, takes it off the screen, and changes its runtime
  // shape: the bits of WEB0_PL_SHAPE_* the caller wrote. The window of
  // `show: false` comes on the screen here, once the page showed it (1303).
  void Show();
  void Hide();
  void SetShape(uint32_t shape, uint32_t shape_have);
  void Focus();
  void Minimize();
  void Maximize();
  void Restore();
  void SetTitle(const std::u16string& title);

 private:
  Window(WindowManager* manager,
         int64_t id,
         WindowTrust trust,
         CapSet cap,
         std::unique_ptr<content::WebContents> contents,
         const NativeWindowOptions& opt,
         NavPolicy nav);

  // The window covers the screen, or stops to, and the page is told.
  void SetFullscreen(bool fullscreen);

  // Whether the top document of an application window of this client may act
  // on itself: the frame is the main one, its origin is trusted, and the
  // window holds `need` (1602). `frame` may be the main frame the caller
  // fetched, or the frame that asked.
  bool PageMayAct(content::RenderFrameHost* frame,
                  const std::optional<CapSet>& need) const;

  // The base the page paints on and the color under it, from the transparent
  // shape and the background the ask wrote (1303).
  void ApplyBackground();

  // Tells the manager of an event the native window or the page did not
  // make: ready, title, unresponsive (1303).
  void TellEvent(WindowEventKind kind, const std::u16string& title = std::u16string());

  // content::WebContentsDelegate:
  content::WebContents* AddNewContents(
      content::WebContents* source,
      std::unique_ptr<content::WebContents> new_contents,
      const GURL& target_url,
      ui::mojom::WindowOpenDisposition disposition,
      const blink::mojom::WindowFeatures& feature,
      bool user_gesture,
      bool* was_blocked) override;
  bool IsWebContentsCreationOverridden(
      content::RenderFrameHost* opener,
      content::SiteInstance* source_site_instance,
      content::mojom::WindowContainerType window_container_type,
      const GURL& opener_url,
      const std::string& frame_name,
      const GURL& target_url) override;
  content::WebContents* CreateCustomWebContents(
      content::RenderFrameHost* opener,
      content::SiteInstance* source_site_instance,
      bool is_new_browsing_instance,
      const GURL& opener_url,
      const std::string& frame_name,
      const GURL& target_url,
      ui::mojom::WindowOpenDisposition disposition,
      const blink::mojom::WindowFeatures& feature,
      const content::StoragePartitionConfig& partition_config,
      content::SessionStorageNamespaceHandle* session_storage_namespace) override;
  void CloseContents(content::WebContents* source) override;
  void ActivateContents(content::WebContents* contents) override;
  void SetContentsBounds(content::WebContents* source,
                         const gfx::Rect& bounds) override;
  std::optional<gfx::Rect> GetWindowBoundsInScreen() override;
  ui::mojom::WindowShowState GetWindowShowState() const override;
  bool GetIsAlwaysOnTopPopup() override;
  bool CanUseWindowingControls(content::RenderFrameHost* requesting_frame) override;
  void MinimizeFromWebAPI() override;
  void MaximizeFromWebAPI() override;
  void RestoreFromWebAPI() override;
  void SetResizableFromWebAPI(bool resizable) override;
  bool HandleKeyboardEvent(content::WebContents* source,
                           const input::NativeWebKeyboardEvent& event) override;
  // A drag from outside over the page: let in while the feature `drag-drop`
  // is on.
  bool CanDragEnter(content::WebContents* source,
                    const content::DropData& data,
                    blink::DragOperationsMask operations_allowed) override;
  // The dialogs of a page come up nowhere: //content answers them itself,
  // as Cancel would have. A page that leaves is left to.
  bool ShouldSuppressDialogs(content::WebContents* source) override;
  // The page asks its user for files.
  void RunFileChooser(content::RenderFrameHost* render_frame_host,
                      scoped_refptr<content::FileSelectListener> listener,
                      const blink::mojom::FileChooserParams& params) override;
  void RendererUnresponsive(
      content::WebContents* source,
      content::RenderWidgetHost* render_widget_host,
      base::RepeatingClosure hang_monitor_restarter) override;
  void RendererResponsive(
      content::WebContents* source,
      content::RenderWidgetHost* render_widget_host) override;
  // The page asks for the camera or the microphone: the policy of the config
  // says yes or no, as for any permission.
  void RequestMediaAccessPermission(
      content::WebContents* web_contents,
      const content::MediaStreamRequest& request,
      content::MediaResponseCallback callback) override;
  bool CheckMediaAccessPermission(content::RenderFrameHost* render_frame_host,
                                  const url::Origin& security_origin,
                                  blink::mojom::MediaStreamType type) override;
  void RequestPointerLock(content::WebContents* web_contents,
                          bool user_gesture,
                          bool last_unlocked_by_target) override;
  void EnterFullscreenModeForTab(
      content::RenderFrameHost* requesting_frame,
      const blink::mojom::FullscreenOptions& opt) override;
  void ExitFullscreenModeForTab(content::WebContents* web_contents) override;
  bool IsFullscreenForTabOrPending(
      const content::WebContents* web_contents) override;

  // content::WebContentsObserver:
  void TitleWasSet(content::NavigationEntry* entry) override;
  // The first document of the window finished loading: the window is ready,
  // and a script that kept it off the screen shows it now (1303).
  void DocumentOnLoadCompletedInPrimaryMainFrame() override;
  // The window publishes the grant of its next main document here, before
  // the renderer commits it: a page may import a builtin module as soon as
  // its scripts run (1603).
  void ReadyToCommitNavigation(content::NavigationHandle* navigation) override;
  void DidFinishNavigation(
      content::NavigationHandle* navigation_handle) override;
  void PrimaryMainFrameRenderProcessGone(
      base::TerminationStatus status) override;
  void OnDidAddMessageToConsole(
      content::RenderFrameHost* source_frame,
      blink::mojom::ConsoleMessageLevel log_level,
      const std::u16string& message,
      int32_t line_no,
      const std::u16string& source_id,
      const std::optional<std::u16string>& untrusted_stack_trace) override;

  // NativeWindow::Observer:
  bool CloseAsk() override;
  void WindowClosed() override;
  void WindowLeftFullscreen() override;
  void ZoomAsked(int step) override;
  void WindowEvent(NativeWindowEvent event) override;

  std::unique_ptr<content::WebContents> contents_;
  std::unique_ptr<NativeWindow> native_;
  raw_ptr<WindowManager> manager_;
  const int64_t id_;
  const uint32_t generation_ = 1;
  const WindowTrust trust_;
  // What a caller may do with this window (1602). An application page gets
  // `win:read` and `win:write` unless the startup script says otherwise; a
  // web window gets nothing.
  const CapSet cap_;
  // Where a top level navigation that leaves the trusted origins goes.
  const NavPolicy nav_;
  // The window stays above the others.
  bool on_top_;
  // The window is on its way out: a write queued behind the close answers no
  // window.
  bool closing_ = false;
  // The least and the most content size of the window, as the ask or the
  // config named them (1303): the writes of the bounds clamp with these, not
  // with the default of the client.
  gfx::Size min_size_;
  gfx::Size max_size_;
  // The text of the title bar, as the window has it now (1303).
  std::u16string title_;
  // The first document said it is ready, once (1303).
  bool ready_sent_ = false;
  // The page of the last load that did not come, where one is showing.
  GURL error_page_;
  // The page asked for the fullscreen, and has not left it.
  bool is_fullscreen_;
  // The window shows the desktop through where the page paints nothing.
  bool transparent_ = false;
  // The color the ask wrote under the page, where it wrote one, packed
  // 0xRRGGBBAA (1303).
  bool background_have_ = false;
  uint32_t background_ = 0;
  // The request for files the page has up, if any.
  scoped_refptr<FileDialog> file_dialog_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_H_
