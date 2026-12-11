#ifndef WEB0_CLIENT_WINDOW_WRITE_H_
#define WEB0_CLIENT_WINDOW_WRITE_H_

#include <utility>
#include <vector>

#include "base/functional/callback.h"
#include "ui/gfx/geometry/rect.h"

namespace web0 {

// One kind of write of the content area of a window, coalesced over a turn of
// the loop: the last value of the turn wins, the turn is applied once, and
// every waiter hears where the window landed (1301, 1302). The state is pure:
// the caller posts the turn and applies the value.
template <typename T>
class WindowWrite {
 public:
  // One waiter of the write: whether it landed, and the content area the
  // window answered with.
  using Done = base::OnceCallback<void(bool, const gfx::Rect&)>;

  // Adds the value of this turn and its waiter. True where the caller must
  // post the turn: the first write of a turn.
  bool Add(T value, Done done) {
    value_ = std::move(value);
    if (done) {
      waiters_.push_back(std::move(done));
    }
    if (posted_) {
      return false;
    }
    posted_ = true;
    return true;
  }

  const T& value() const { return value_; }
  bool posted() const { return posted_; }

  // The waiters of the turn, and the turn ready for the next one.
  std::vector<Done> TakeWaiters() {
    posted_ = false;
    return std::move(waiters_);
  }

  // Answers every waiter with where the window landed, or that it was gone.
  // Each waiter runs exactly once.
  static void Answer(std::vector<Done> waiters,
                     bool ok,
                     const gfx::Rect& bounds) {
    for (Done& done : waiters) {
      std::move(done).Run(ok, bounds);
    }
  }

 private:
  bool posted_ = false;
  T value_{};
  std::vector<Done> waiters_;
};

}  // namespace web0

#endif  // WEB0_CLIENT_WINDOW_WRITE_H_
