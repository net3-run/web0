#include "web0/plugin/buffer.h"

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
  ++StateOf(pinned).pins;
  return pin;
}

void BufferTable::Unpin(web0_pl_buf_pin_t pin) {
  const auto* entry = pin_.Get(pin);
  if (!entry) {
    return;
  }
  const void* pinned = entry->value.get();
  if (const auto at = state_li_.find(pinned); at != state_li_.end()) {
    --at->second.pins;
    Prune(pinned);
  }
  pin_.Release(pin);
}

bool BufferTable::Borrow(const void* store, bool exclusive) {
  if (closed_ || !store) {
    return false;
  }
  StoreState& state = StateOf(store);
  // An exclusive borrow aliases no other borrow of the store and no pin of it;
  // a shared one aliases no exclusive borrow.
  const bool taken = exclusive ? state.exclusive != 0 || state.shared != 0 ||
                                    state.pins != 0
                              : state.exclusive != 0;
  if (taken) {
    Prune(store);
    return false;
  }
  if (exclusive) {
    ++state.exclusive;
  } else {
    ++state.shared;
  }
  borrow_li_.push_back(BorrowEvent{store, exclusive});
  return true;
}

size_t BufferTable::EnterCall() const {
  return borrow_li_.size();
}

void BufferTable::LeaveCall(size_t mark) {
  // The borrows of a call go back in the order it took them; the events of the
  // call around it are the ones before its mark.
  while (borrow_li_.size() > mark) {
    const BorrowEvent event = borrow_li_.back();
    borrow_li_.pop_back();
    const auto at = state_li_.find(event.store);
    if (at == state_li_.end()) {
      continue;
    }
    if (event.exclusive) {
      --at->second.exclusive;
    } else {
      --at->second.shared;
    }
    Prune(event.store);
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

BufferTable::StoreState& BufferTable::StateOf(const void* store) {
  return state_li_.try_emplace(store).first->second;
}

void BufferTable::Prune(const void* store) {
  const auto at = state_li_.find(store);
  if (at != state_li_.end() && at->second.pins == 0 &&
      at->second.shared == 0 && at->second.exclusive == 0) {
    state_li_.erase(at);
  }
}

bool BufferTable::IsExclusive(const void* store) const {
  const auto at = state_li_.find(store);
  return at != state_li_.end() && at->second.exclusive != 0;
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
  state_li_.clear();
  borrow_li_.clear();
}

}  // namespace web0
