#ifndef WEB0_CLIENT_WINDOW_H_
#define WEB0_CLIENT_WINDOW_H_

#include <memory>
#include <string>

#include "base/memory/raw_ptr.h"
#include "base/memory/scoped_refptr.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/web_contents_observer.h"
#include "url/gurl.h"
#include "web0/client/file_dialog.h"
#include "web0/platform/native_window.h"

namespace content {
class BrowserContext;
class FileSelectListener;
class NavigationEntry;
class NavigationHandle;
class RenderFrameHost;
class RenderWidgetHost;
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

// One page: a WebContents in a native window. The owner hears when the window
// is gone, by the close box or by the page, and decides what goes then. A
// page of this window asking for a new window gets one from here.
class Window : public content::WebContentsDelegate,
               public content::WebContentsObserver,
               public NativeWindow::Observer {
 public:
  class Observer {
   public:
    // A page asked for a new window and got one: the owner takes it.
    virtual void WindowOpened(std::unique_ptr<Window> window) = 0;

    // The window has closed. The call comes from inside the native close:
    // the owner lets `window` go later, not under the call.
    virtual void WindowClosed(Window* window) = 0;

   protected:
    ~Observer() = default;
  };

  // A window on the screen that loads `url`.
  static std::unique_ptr<Window> Create(content::BrowserContext* profile,
                                        const GURL& url,
                                        const NativeWindowOptions& opt,
                                        Observer* observer);

  // A window on the screen around a WebContents that //content made: a page
  // asked for a new window. What it loads is //content's to start.
  static std::unique_ptr<Window> Adopt(
      std::unique_ptr<content::WebContents> contents,
      const NativeWindowOptions& opt,
      Observer* observer);

  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  ~Window() override;

  content::WebContents* web_contents() const { return contents_.get(); }

  // Closes the window; the owner hears of it after.
  void Close();

 private:
  Window(std::unique_ptr<content::WebContents> contents,
         const NativeWindowOptions& opt,
         Observer* observer);

  // The window covers the screen, or stops to, and the page is told.
  void SetFullscreen(bool fullscreen);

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
  void CloseContents(content::WebContents* source) override;
  void ActivateContents(content::WebContents* contents) override;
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
  void WindowClosed() override;
  void WindowLeftFullscreen() override;
  void ZoomAsked(int step) override;

  std::unique_ptr<content::WebContents> contents_;
  std::unique_ptr<NativeWindow> native_;
  raw_ptr<Observer> observer_;
  // The page asked for the fullscreen, and has not left it.
  bool is_fullscreen_ = false;
  // The request for files the page has up, if any.
  scoped_refptr<FileDialog> file_dialog_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_H_
