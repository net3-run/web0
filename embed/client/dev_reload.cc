#include "web0/client/dev_reload.h"

#include "web0/web0_buildflags.h"

#if BUILDFLAG(WEB0_DEV)

#include <unistd.h>

#include <cerrno>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "base/functional/callback.h"

#endif  // BUILDFLAG(WEB0_DEV)

namespace web0 {

#if BUILDFLAG(WEB0_DEV)

namespace {

// The one line the protocol of the dev build carries (2005). A line that says
// anything else is ignored: the protocol has one word, so it stays a word.
constexpr std::string_view kReloadLine = "reload";

// The reads of the standard input, buffered into lines by hand. Nothing else
// of the client reads, so the reader takes the whole stream and never writes.
// The plain descriptor, not the streams of the standard library: the reader
// blocks on `read` for the life of the process, and no static object of a
// runtime is ever touched on the way out.
void ReadLines(const base::RepeatingClosure& on_reload) {
  char buf[512];
  std::string carry;
  for (;;) {
    const ssize_t got = read(STDIN_FILENO, buf, sizeof(buf));
    if (got < 0) {
      if (errno == EINTR) {
        continue;
      }
      break;
    }
    if (got == 0) {
      // The end of the input ends the reader, not the client: the driver of
      // `web0 dev` holds the pipe, and a client whose pipe closed keeps
      // running until it quits for its own reasons (2005). The tail without
      // a newline of its own is the last line of the stream, as the line
      // protocol reads it.
      std::string_view line(carry);
      if (line.ends_with('\r')) {
        line.remove_suffix(1);
      }
      if (line == kReloadLine) {
        on_reload.Run();
      }
      break;
    }
    carry.append(buf, static_cast<size_t>(got));
    size_t at = carry.find('\n');
    while (at != std::string::npos) {
      std::string_view line(carry);
      line = line.substr(0, at);
      // The end of a line may carry the one a carrier of Windows text left.
      if (line.ends_with('\r')) {
        line.remove_suffix(1);
      }
      if (line == kReloadLine) {
        on_reload.Run();
      }
      carry.erase(0, at + 1);
      at = carry.find('\n');
    }
  }
}

}  // namespace

void StartDevReloadListener(base::RepeatingClosure on_reload) {
  // Detached: the thread blocks on the read, and the end of the process takes
  // it with everything else. A listener that outlives no state of its own has
  // nothing to join, and a joinable one would hold the shutdown on a read
  // that may never come back.
  std::thread(ReadLines, std::move(on_reload)).detach();
}

#else

void StartDevReloadListener(base::RepeatingClosure) {}

#endif  // BUILDFLAG(WEB0_DEV)

}  // namespace web0
