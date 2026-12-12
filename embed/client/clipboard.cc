#include "web0/client/clipboard.h"

#include "build/buildflag.h"
#include "web0/web0_buildflags.h"

#if !BUILDFLAG(WEB0_CLIPBOARD)
#include "components/headless/clipboard/headless_clipboard.h"
#endif

namespace web0 {

void InstallClipboard() {
#if BUILDFLAG(WEB0_CLIPBOARD)
  // The clipboard of the system is the one of //content: nothing is put in
  // its place.
#else
  // One in memory: a page reads what this process wrote, and nothing of the
  // system is read or written.
  headless::SetHeadlessClipboardForCurrentThread();
#endif
}

}  // namespace web0
