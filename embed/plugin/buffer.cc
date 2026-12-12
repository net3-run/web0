#include "web0/plugin/buffer.h"

#include <algorithm>
#include <cstdint>
#include <utility>

namespace web0 {

BufferTable::BufferTable(v8::Isolate* isolate) : isolate_(isolate) {
  live_ = new web0_pl_buf_live;
}

BufferTable::~BufferTable() {
  Close();
}

uint64_t BufferTable::AddPending(std::unique_ptr<v8::BackingStore> store,
                                 size_t len,
                                 uint8_t** data) {
  if (closed_ || !store || (len != 0 && !store->Data())) {
    return 0;
  }
  const uint64_t token = pending_.Add(std::move(store));
  if (token == 0) {
    return 0;
  }
  const size_t at = pending_.SlotOf(token);
  if (pending_len_li_.size() <= at) {
    pending_len_li_.resize(at + 1, 0);
  }
  pending_len_li_[at] = len;
  // The bytes of an empty allocation are null, and no empty slice points
  // anywhere.
  if (data) {
    *data = len == 0
                ? nullptr
                : static_cast<uint8_t*>(pending_.Get(token)->value->Data());
  }
  return token;
}

bool BufferTable::PendingLen(uint64_t token, size_t* len) const {
  if (!pending_.Get(token) || !len) {
    return false;
  }
  *len = pending_len_li_[pending_.SlotOf(token)];
  return true;
}

std::unique_ptr<v8::BackingStore> BufferTable::TakePending(uint64_t token) {
  std::unique_ptr<v8::BackingStore> store;
  if (!pending_.Take(token, &store)) {
    return nullptr;
  }
  return store;
}

void BufferTable::Abort(uint64_t token) {
  // The store leaves the table and goes with the unique pointer.
  TakePending(token);
}

web0_pl_buf_pin_t BufferTable::Pin(std::shared_ptr<v8::BackingStore> store) {
  if (closed_ || !store || IsExclusive(store.get())) {
    return 0;
  }
  const void* pinned = store.get();
  const web0_pl_buf_pin_t pin = pin_.Add(std::move(store));
  if (pin == 0) {
    return 0;
  }
  AddPinStore(pinned);
  return pin;
}

void BufferTable::Unpin(web0_pl_buf_pin_t pin) {
  const auto* entry = pin_.Get(pin);
  if (!entry) {
    return;
  }
  RemovePinStore(entry->value.get());
  pin_.Release(pin);
}

bool BufferTable::Borrow(const void* store, bool exclusive) {
  if (closed_ || !store) {
    return false;
  }
  for (const BorrowEvent& event : borrow_li_) {
    if (event.store != store) {
      continue;
    }
    // An exclusive borrow aliases no other borrow of the store, and a shared
    // one aliases no exclusive borrow.
    if (event.exclusive || exclusive) {
      return false;
    }
  }
  // A pinned store is read through a reference the plugin keeps: no exclusive
  // borrow may point at the same bytes.
  if (exclusive && IsPinned(store)) {
    return false;
  }
  borrow_li_.push_back(BorrowEvent{store, exclusive});
  return true;
}

size_t BufferTable::EnterCall() const {
  return borrow_li_.size();
}

void BufferTable::LeaveCall(size_t mark) {
  if (borrow_li_.size() > mark) {
    borrow_li_.resize(mark);
  }
}

web0_pl_buf_live* BufferTable::AcquireLive() {
  if (closed_ || !live_) {
    return nullptr;
  }
  live_->refs.fetch_add(1, std::memory_order_acq_rel);
  return live_;
}

// static
void BufferTable::ReleaseLive(web0_pl_buf_live* live) {
  if (!live) {
    return;
  }
  if (live->refs.fetch_sub(1, std::memory_order_acq_rel) == 1) {
    delete live;
  }
}

bool BufferTable::IsExclusive(const void* store) const {
  return std::any_of(borrow_li_.begin(), borrow_li_.end(),
                     [store](const BorrowEvent& event) {
                       return event.store == store && event.exclusive;
                     });
}

bool BufferTable::IsPinned(const void* store) const {
  return std::any_of(pin_count_li_.begin(), pin_count_li_.end(),
                     [store](const PinCount& pin) {
                       return pin.store == store && pin.count > 0;
                     });
}

void BufferTable::AddPinStore(const void* store) {
  const auto at = std::find_if(pin_count_li_.begin(), pin_count_li_.end(),
                               [store](const PinCount& pin) {
                                 return pin.store == store;
                               });
  if (at != pin_count_li_.end()) {
    ++at->count;
    return;
  }
  pin_count_li_.push_back(PinCount{store, 1});
}

void BufferTable::RemovePinStore(const void* store) {
  const auto at = std::find_if(pin_count_li_.begin(), pin_count_li_.end(),
                               [store](const PinCount& pin) {
                                 return pin.store == store;
                               });
  if (at == pin_count_li_.end()) {
    return;
  }
  if (--at->count <= 0) {
    pin_count_li_.erase(at);
  }
}

void BufferTable::Close() {
  if (closed_) {
    return;
  }
  closed_ = true;
  // The flag goes first: a value the plugin kept reads it instead of memory
  // that is about to go.
  if (live_) {
    live_->alive.store(0, std::memory_order_release);
    ReleaseLive(live_);
    live_ = nullptr;
  }
  // The allocations that were not committed go with their stores; the pins let
  // their stores go, and a GC may free them once V8 has no buffer left.
  pending_.Clear();
  pending_len_li_.clear();
  pin_.Clear();
  borrow_li_.clear();
  pin_count_li_.clear();
}

}  // namespace web0
