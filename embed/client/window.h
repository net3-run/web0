#ifndef WEB0_CLIENT_WINDOW_H_
#define WEB0_CLIENT_WINDOW_H_

#include <memory>

#include "base/memory/raw_ptr.h"
#include "content/public/browser/web_contents_delegate.h"
#include "content/public/browser/web_contents_observer.h"
#include "url/gurl.h"

namespace content {
class BrowserContext;
class WebContents;
}  // namespace content

namespace web0 {

class NativeWindow;

// One page: a WebContents in a native window. The owner hears when the window
// is gone, by the close box or by the page, and decides what goes then.
class Window : public content::WebContentsDelegate,
               public content::WebContentsObserver {
 public:
  class Observer {
   public:
    // The native window has closed. The call comes from inside the native
    // close: the owner lets `window` go later, not under the call.
    virtual void WindowClosed(Window* window) = 0;

   protected:
    ~Observer() = default;
  };

  // A window on the screen that loads `url`.
  static std::unique_ptr<Window> Create(content::BrowserContext* profile,
                                        const GURL& url,
                                        Observer* observer);

  Window(const Window&) = delete;
  Window& operator=(const Window&) = delete;
  ~Window() override;

  content::WebContents* web_contents() const { return contents_.get(); }

  // Closes the window; the owner hears of it after.
  void Close();

 private:
  Window(std::unique_ptr<content::WebContents> contents, Observer* observer);

  // The native window has closed.
  void Closed();

  // content::WebContentsDelegate:
  void CloseContents(content::WebContents* source) override;

  std::unique_ptr<content::WebContents> contents_;
  std::unique_ptr<NativeWindow> native_;
  raw_ptr<Observer> observer_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_H_
