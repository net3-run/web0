#include "web0/client/window.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/memory/ptr_util.h"
#include "content/public/browser/navigation_controller.h"
#include "content/public/browser/web_contents.h"
#include "ui/base/page_transition_types.h"
#include "web0/platform/native_window.h"

namespace web0 {

// static
std::unique_ptr<Window> Window::Create(content::BrowserContext* profile,
                                       const GURL& url,
                                       Observer* observer) {
  content::WebContents::CreateParams params(profile);
  auto window = base::WrapUnique(
      new Window(content::WebContents::Create(params), observer));
  // The page is put on the screen before it loads, so the first frame has a
  // window to go to.
  window->native_ = NativeWindow::Create(
      window->contents_->GetNativeView(),
      base::BindOnce(&Window::Closed, base::Unretained(window.get())));
  if (!url.is_empty()) {
    content::NavigationController::LoadURLParams load_params(url);
    load_params.transition_type = ui::PAGE_TRANSITION_TYPED;
    window->contents_->GetController().LoadURLWithParams(load_params);
  }
  return window;
}

Window::Window(std::unique_ptr<content::WebContents> contents,
               Observer* observer)
    : WebContentsObserver(contents.get()),
      contents_(std::move(contents)),
      observer_(observer) {
  contents_->SetDelegate(this);
}

Window::~Window() {
  // The native window goes first: it is what shows the page.
  native_.reset();
  contents_->SetDelegate(nullptr);
  contents_.reset();
}

void Window::Close() {
  // Closed() follows from inside, under the call of the native close. The
  // owner drops this window on a later turn of the loop, not under it.
  native_->Close();
}

void Window::Closed() {
  observer_->WindowClosed(this);
}

void Window::CloseContents(content::WebContents* /* source */) {
  // The page asked to close its own window.
  Close();
}

}  // namespace web0
