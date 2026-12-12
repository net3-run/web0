#ifndef WEB0_CLIENT_CLIPBOARD_H_
#define WEB0_CLIENT_CLIPBOARD_H_

namespace web0 {

// Puts the clipboard of the pages where the feature `clipboard` says: the one
// of the system, or one in memory. It is called before the first use: the
// clipboard of a thread is made once.
void InstallClipboard();

}  // namespace web0

#endif  // WEB0_CLIENT_CLIPBOARD_H_
