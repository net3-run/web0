#import "web0/platform/mac/application_mac.h"

#import <Cocoa/Cocoa.h>

#include <utility>

#include "base/check.h"
#include "base/no_destructor.h"
#include "base/observer_list.h"
#include "components/remote_cocoa/app_shim/cr_application.h"
#include "content/public/browser/native_event_processor_mac.h"
#include "content/public/browser/native_event_processor_observer_mac.h"

// CrApplication has what //content and the message pump expect of the
// application of a Chromium embedder. The client adds the observers of its
// native events, the ones the measures of responsiveness listen to.
@interface Web0Application : CrApplication <NativeEventProcessor>
@end

@implementation Web0Application {
  base::ObserverList<content::NativeEventProcessorObserver>::Unchecked
      _observers;
}

- (void)sendEvent:(NSEvent*)event {
  content::ScopedNotifyNativeEventProcessorObserver notify(&_observers, event);
  [super sendEvent:event];
}

- (void)addNativeEventProcessorObserver:
    (content::NativeEventProcessorObserver*)observer {
  _observers.AddObserver(observer);
}

- (void)removeNativeEventProcessorObserver:
    (content::NativeEventProcessorObserver*)observer {
  _observers.RemoveObserver(observer);
}

@end

// The application on its quit: the client is told, AppKit is kept out.
@interface Web0ApplicationDelegate : NSObject <NSApplicationDelegate>
@end

@implementation Web0ApplicationDelegate

- (NSApplicationTerminateReply)applicationShouldTerminate:
    (NSApplication*)sender {
  // Before the loop runs, and after it ended, there is no handler: the
  // quit is left without an effect.
  if (!web0::QuitHandler().is_null()) {
    web0::QuitHandler().Run();
  }
  // Never under the hand of AppKit: the client ends its own loop, and
  // //content shuts the process down step by step from there.
  return NSTerminateCancel;
}

@end

namespace web0 {

namespace {

// `NSApp.delegate` is not kept by the application: the delegate lives here
// for the life of the process.
Web0ApplicationDelegate* g_delegate = nil;

}  // namespace

base::RepeatingClosure& QuitHandler() {
  static base::NoDestructor<base::RepeatingClosure> handler;
  return *handler;
}

void RegisterApplication() {
  [Web0Application sharedApplication];
  CHECK([NSApp isKindOfClass:[Web0Application class]]);
  g_delegate = [[Web0ApplicationDelegate alloc] init];
  [NSApp setDelegate:g_delegate];
}

void SetQuitHandler(base::RepeatingClosure quit_handler) {
  QuitHandler() = std::move(quit_handler);
}

}  // namespace web0
