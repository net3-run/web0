#include "web0/plugin/delivery.h"

#include <utility>

#include "v8/include/v8-array-buffer.h"

namespace web0 {

size_t MessageBytes(const HostMessage& message) {
  size_t total = message.bytes.size();
  for (const std::shared_ptr<v8::BackingStore>& store : message.store_li) {
    total += store ? store->ByteLength() : 0;
  }
  return total;
}

DeliveryBudget::DeliveryBudget(size_t cap) : cap_(cap) {}

DeliveryBudget::Ticket::Ticket() = default;

DeliveryBudget::~DeliveryBudget() = default;

bool DeliveryBudget::TryReserve(Ticket* out) {
  if (in_flight_.load(std::memory_order_acquire) -
          dropped_.load(std::memory_order_acquire) >=
      cap_) {
    return false;
  }
  Reserve(out);
  return true;
}

void DeliveryBudget::Reserve(Ticket* out) {
  out->Reset();
  in_flight_.fetch_add(1, std::memory_order_acq_rel);
  out->budget_ = base::WrapRefCounted(this);
}

DeliveryBudget::Ticket::Ticket(Ticket&& other) noexcept
    : budget_(std::move(other.budget_)), dropped_(other.dropped_) {
  other.dropped_ = false;
}

DeliveryBudget::Ticket& DeliveryBudget::Ticket::operator=(
    Ticket&& other) noexcept {
  if (this != &other) {
    Reset();
    budget_ = std::move(other.budget_);
    dropped_ = other.dropped_;
    other.dropped_ = false;
  }
  return *this;
}

DeliveryBudget::Ticket::~Ticket() {
  Reset();
}

void DeliveryBudget::Ticket::MarkDropped() {
  if (!budget_ || dropped_) {
    return;
  }
  dropped_ = true;
  budget_->dropped_.fetch_add(1, std::memory_order_acq_rel);
}

void DeliveryBudget::Ticket::Revive() {
  if (!budget_ || !dropped_) {
    return;
  }
  dropped_ = false;
  budget_->dropped_.fetch_sub(1, std::memory_order_acq_rel);
}

void DeliveryBudget::Ticket::Reset() {
  if (!budget_) {
    return;
  }
  budget_->in_flight_.fetch_sub(1, std::memory_order_acq_rel);
  if (dropped_) {
    budget_->dropped_.fetch_sub(1, std::memory_order_acq_rel);
    dropped_ = false;
  }
  budget_ = nullptr;
}

PendingAsk::PendingAsk() = default;

PendingAsk::PendingAsk(PendingAsk&& other) = default;

PendingAsk& PendingAsk::operator=(PendingAsk&& other) = default;

PendingAsk::~PendingAsk() = default;

bool PendingAsk::Answer(bool open) {
  if (state_ != State::kPending) {
    return false;
  }
  state_ = open ? State::kOpen : State::kBlocked;
  return true;
}

bool PendingAsk::Prevent() {
  if (decided_) {
    return false;
  }
  prevented_ = true;
  return true;
}

bool PendingAsk::Timeout() {
  if (state_ != State::kPending) {
    return false;
  }
  state_ = State::kTimedOut;
  return true;
}

bool PendingAsk::Decide(bool* allowed, AskDone* out) {
  if (decided_) {
    return false;
  }
  decided_ = true;
  *allowed = !prevented_;
  state_ = *allowed ? State::kOpen : State::kBlocked;
  *out = std::move(done);
  return true;
}

AskTable::AskTable() = default;

AskTable::AskTable(AskTable&& other) = default;

AskTable& AskTable::operator=(AskTable&& other) = default;

AskTable::~AskTable() = default;

PendingAsk* AskTable::Find(uint64_t id) {
  const auto at = ask_li_.find(id);
  return at == ask_li_.end() ? nullptr : &at->second;
}

bool AskTable::Answer(uint64_t id, bool open) {
  PendingAsk* ask = Find(id);
  return ask && ask->Answer(open);
}

bool AskTable::Timeout(uint64_t id) {
  PendingAsk* ask = Find(id);
  return ask && ask->Timeout();
}

std::optional<PendingAsk::State> AskTable::State(uint64_t id) const {
  const auto at = ask_li_.find(id);
  if (at == ask_li_.end()) {
    return std::nullopt;
  }
  return at->second.state();
}

}  // namespace web0
