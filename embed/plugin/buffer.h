#ifndef WEB0_PLUGIN_BUFFER_H_
#define WEB0_PLUGIN_BUFFER_H_

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-forward.h"
#include "web0/include/web0_plugin.h"

// The life of the bytes of a context (0305). A value the plugin keeps past the
// call holds a reference: the close of the context marks the block dead before
// it frees the stores, and the plugin reads the flag instead of freed memory.
// The block lives on the heap of the process, so the reference outlives the
// context.
struct web0_pl_buf_live {
  std::atomic<int32_t> refs{1};
  std::atomic<int32_t> alive{1};
};

namespace web0 {

// The bytes of one context (0305): the allocations a plugin made and has not
// committed, the backing stores it pinned, the stores its call under way
// borrows, and the life of all of them.
//
// A plugin never hands memory to V8: the build enables the sandbox, and a
// backing store of an ArrayBuffer must live inside it. So `ArrayBuffer::
// NewBackingStore(isolate, len, ...)` makes the memory here, the plugin writes
// into it, and a commit wraps it in a `Uint8Array`. The table lives on the
// thread of the isolate of the context and holds no V8 handle, only stores.
class BufferTable {
 public:
  explicit BufferTable(v8::Isolate* isolate);
  BufferTable(const BufferTable&) = delete;
  BufferTable& operator=(const BufferTable&) = delete;
  ~BufferTable();

  v8::Isolate* isolate() const { return isolate_; }

  // An in-sandbox allocation of `len` bytes, waiting for a commit. The caller
  // makes it (zeroed, for the bytes the plugin may read), and the token names
  // it, 0 where the table is full. `data` is its bytes, null for a length of 0.
  // A null store, and one with a length but no bytes, are refused.
  uint64_t AddPending(std::unique_ptr<v8::BackingStore> store,
                      size_t len,
                      uint8_t** data);
  // The length of the allocation `token` into `len`: false where the token names
  // no allocation of this table.
  bool PendingLen(uint64_t token, size_t* len) const;
  // The store of `token`, which leaves the table: the caller owns it. Null where
  // the token names no allocation.
  std::unique_ptr<v8::BackingStore> TakePending(uint64_t token);
  // Frees an allocation that was not committed. An unknown token, and one that
  // was committed, are a no-op.
  void Abort(uint64_t token);

  // Keeps `store` for the life of the pin and answers the pin, 0 where the table
  // is full, or where the store is borrowed exclusively by the call under way:
  // a pin is another shared borrow, and it must not alias a `&mut [u8]`.
  web0_pl_buf_pin_t Pin(std::shared_ptr<v8::BackingStore> store);
  // The store of `pin`, empty where the pin is unknown: the caller checks.
  std::shared_ptr<v8::BackingStore> Pinned(web0_pl_buf_pin_t pin) const;
  // Releases `pin` once; a second unpin of the same pin is a no-op.
  void Unpin(web0_pl_buf_pin_t pin);

  // The borrows of the call under way. One store is borrowed shared any number
  // of times or exclusively once: an exclusive borrow under a shared one, a
  // shared borrow under an exclusive one, and a second exclusive borrow all
  // answer false, and so does an exclusive borrow of a pinned store. `EnterCall`
  // and `LeaveCall` mark a call, and its borrows go back with it, a call that
  // threw too.
  bool Borrow(const void* store, bool exclusive);
  size_t EnterCall() const;
  void LeaveCall(size_t mark);

  // A reference to the life of the bytes, 0 once the table is closed: the plugin
  // releases it with `ReleaseLive`.
  web0_pl_buf_live* AcquireLive();
  static void ReleaseLive(web0_pl_buf_live* live);

  bool is_closed() const { return closed_; }

  // Marks the bytes dead and lets every allocation, pin and borrow go. The
  // context is going away.
  void Close();

 private:
  // One allocation or one pin: a generation and a value, addressed by the low
  // bits of a token.
  template <typename T>
  struct Entry {
    uint64_t generation = 0;
    bool used = false;
    T value;
  };

  template <typename T>
  struct Table {
    std::vector<Entry<T>> entry_li;
    std::vector<size_t> free_li;
  };

  // One borrow event of the call under way; the events of a call are the ones
  // past its mark, and a store borrowed twice has two of them.
  struct BorrowEvent {
    const void* store;
    bool exclusive;
  };

  // The pins of one store: the ones of the call under way and the ones that
  // outlive it.
  struct PinCount {
    const void* store;
    int32_t count;
  };

  template <typename T>
  static Entry<T>* Find(Table<T>& table, uint64_t token);
  template <typename T>
  static const Entry<T>* Find(const Table<T>& table, uint64_t token);
  template <typename T>
  static size_t Acquire(Table<T>& table);
  template <typename T>
  static void Release(Table<T>& table, size_t at);

  // Whether the call under way borrowed `store` exclusively, and how many pins
  // it has.
  bool IsExclusive(const void* store) const;
  bool IsPinned(const void* store) const;
  void AddPinStore(const void* store);
  void RemovePinStore(const void* store);

  v8::Isolate* const isolate_;
  Table<std::unique_ptr<v8::BackingStore>> pending_;
  Table<std::shared_ptr<v8::BackingStore>> pin_;
  // The lengths of the pending allocations, by slot: a commit wraps exactly the
  // allocated bytes.
  std::vector<size_t> pending_len_li_;
  // The borrows of the call under way, in the order it took them, and the pins
  // of the stores they name.
  std::vector<BorrowEvent> borrow_li_;
  std::vector<PinCount> pin_count_li_;
  web0_pl_buf_live* live_ = nullptr;
  bool closed_ = false;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_BUFFER_H_
