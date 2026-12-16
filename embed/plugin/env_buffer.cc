#include "web0/plugin/plugin_env.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <string_view>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/memory/ref_counted.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-typed-array.h"
#include "web0/plugin/async_task.h"
#include "web0/plugin/buffer.h"
#include "web0/plugin/plugin_context.h"

namespace web0 {

TextArena::TextArena() = default;

TextArena::~TextArena() = default;

void TextArena::Reset(Mark mark) {
  if (page_li_.size() > mark.page + 1) {
    page_li_.erase(page_li_.begin() + mark.page + 1, page_li_.end());
  }
  page_ = mark.page;
  used_ = mark.at;
  // A page made for a text longer than one is no state of the context: it goes
  // back to the fixed size once the call that read that text is over.
  if (page_ < page_li_.size() && page_li_[page_].size() > kPageBytes &&
      used_ < kPageBytes) {
    page_li_[page_].resize(kPageBytes);
  }
}

char* TextArena::Reserve(size_t len) {
  if (page_li_.empty()) {
    page_li_.emplace_back(std::max(kPageBytes, len));
    page_ = 0;
    used_ = 0;
  } else if (used_ + len > page_li_[page_].size()) {
    // The page is full, or a text past its size is the one that comes: the
    // cursor moves on, and a page left by an earlier call comes back as it was.
    ++page_;
    used_ = 0;
    if (page_ == page_li_.size()) {
      page_li_.emplace_back(std::max(kPageBytes, len));
    } else if (page_li_[page_].size() < len) {
      // The page holds no byte of a call under way: the cursor is past it.
      page_li_[page_].resize(len);
    }
  }
  char* const at = UNSAFE_BUFFERS(page_li_[page_].data() + used_);
  used_ += len;
  return at;
}

std::string_view TextArena::Add(v8::Isolate* isolate,
                                v8::Local<v8::String> value) {
  const size_t len = value->Utf8Length(isolate);
  char* const at = Reserve(len);
  const size_t written = value->WriteUtf8(
      isolate, at, len, v8::String::WriteFlags::kReplaceInvalidUtf8);
  return std::string_view(at, written);
}

std::string_view TextArena::Add(std::string_view bytes) {
  char* const at = Reserve(bytes.size());
  if (!bytes.empty()) {
    UNSAFE_BUFFERS(std::memcpy(at, bytes.data(), bytes.size()));
  }
  return std::string_view(at, bytes.size());
}

bool BytesOf(v8::Local<v8::Value> value, bool writable, BufferBytes* out) {
  v8::Local<v8::ArrayBufferBase> buffer;
  if (value->IsArrayBuffer()) {
    buffer = value.As<v8::ArrayBuffer>();
    out->len = buffer->ByteLength();
  } else if (value->IsArrayBufferView()) {
    const auto view = value.As<v8::ArrayBufferView>();
    buffer = view->GetBuffer();
    out->offset = view->ByteOffset();
    out->len = view->ByteLength();
  } else {
    return false;
  }
  if (buffer->IsShared()) {
    return false;
  }
  if (writable && (buffer->WasDetached() || buffer->IsImmutable() ||
                   buffer->IsResizableByUserJavaScript())) {
    return false;
  }
  // The store is read at the borrow point: a view may have been materialized in
  // the heap of V8, and the buffer may have been detached, after the value came
  // in.
  out->store = buffer->GetBackingStore();
  const size_t size = out->store->ByteLength();
  if (out->offset > size || out->len > size - out->offset) {
    return false;
  }
  return out->len == 0 || out->store->Data() != nullptr;
}

// The first byte of a buffer, null for an empty one: the bytes live as long as
// the store does.
const uint8_t* DataOf(const BufferBytes& bytes) {
  if (bytes.len == 0) {
    return nullptr;
  }
  return UNSAFE_BUFFERS(static_cast<const uint8_t*>(bytes.store->Data()) +
                        bytes.offset);
}

// The bytes the plugin fills (0305). The host allocates them inside the sandbox
// of V8, because a backing store of an ArrayBuffer may not point outside it.

// The greatest number of bytes a buffer of this build holds: the limit of an
// ArrayBuffer under the sandbox is the one of its typed arrays.
constexpr size_t MaxBufferLen = v8::Uint8Array::kMaxLength;
static_assert(MaxBufferLen == v8::ArrayBuffer::kMaxByteLength);

// The Uint8Array of `store`, the first `len` of its bytes exposed: on OK the
// host owns the store, and JS frees it once no value holds it.
web0_pl_status_t StoreValue(PluginContext* self,
                            std::unique_ptr<v8::BackingStore> store,
                            size_t len,
                            web0_pl_slot_t* out) {
  std::shared_ptr<v8::BackingStore> shared(std::move(store));
  v8::Local<v8::ArrayBuffer> buffer =
      v8::ArrayBuffer::New(self->isolate(), std::move(shared));
  v8::Local<v8::Uint8Array> view = v8::Uint8Array::New(buffer, 0, len);
  if (view.IsEmpty()) {
    return WEB0_PL_ERR_ARG;
  }
  *out = ValueSlot(ValueWord(view));
  return WEB0_PL_OK;
}

web0_pl_status_t BufAlloc(web0_pl_env_t env,
                          size_t len,
                          uint8_t** data,
                          uint64_t* token) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !data || !token) {
    return WEB0_PL_ERR_ARG;
  }
  if (len > MaxBufferLen) {
    return WEB0_PL_ERR_ARG;
  }
  // The bytes are zeroed: the plugin may read them before it writes, and a
  // commit hands the whole allocation to JS. The cost is the one of the zeroing
  // of a fresh mapping, which the allocator of a backing store pays anyway.
  std::unique_ptr<v8::BackingStore> store = v8::ArrayBuffer::NewBackingStore(
      self->isolate(), len,
      v8::BackingStoreInitializationMode::kZeroInitialized,
      v8::BackingStoreOnFailureMode::kReturnNull);
  if (!store) {
    return WEB0_PL_ERR_ARG;
  }
  const uint64_t id = self->buffer().AddPending(std::move(store), len, data);
  if (id == 0) {
    return WEB0_PL_ERR_ARG;
  }
  *token = id;
  return WEB0_PL_OK;
}

web0_pl_status_t BufCommit(web0_pl_env_t env,
                           uint64_t token,
                           size_t len,
                           web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out) {
    return WEB0_PL_ERR_ARG;
  }
  // The commit wraps all the bytes that were allocated: a shorter length would
  // expose the ArrayBuffer as longer than what the plugin filled, and the
  // commit leaves an allocation it refuses with the plugin.
  size_t allocated = 0;
  if (!self->buffer().PendingLen(token, &allocated) || len != allocated) {
    return WEB0_PL_ERR_ARG;
  }
  std::unique_ptr<v8::BackingStore> store =
      self->buffer().TakePending(token);
  if (!store) {
    return WEB0_PL_ERR_ARG;
  }
  return StoreValue(self, std::move(store), len, out);
}

void BufAbort(web0_pl_env_t env, uint64_t token) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return;
  }
  self->buffer().Abort(token);
}

web0_pl_status_t BufNew(web0_pl_env_t env,
                        const uint8_t* data,
                        size_t len,
                        web0_pl_slot_t* out) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !out) {
    return WEB0_PL_ERR_ARG;
  }
  if ((!data && len != 0) || len > MaxBufferLen) {
    return WEB0_PL_ERR_ARG;
  }
  std::unique_ptr<v8::BackingStore> store = v8::ArrayBuffer::NewBackingStore(
      self->isolate(), len,
      v8::BackingStoreInitializationMode::kUninitialized,
      v8::BackingStoreOnFailureMode::kReturnNull);
  if (!store) {
    return WEB0_PL_ERR_ARG;
  }
  // One copy: the plugin keeps its own bytes, the host keeps these.
  if (len != 0) {
    UNSAFE_BUFFERS(std::memcpy(store->Data(), data, len));
  }
  return StoreValue(self, std::move(store), len, out);
}

web0_pl_status_t BufPin(web0_pl_env_t env,
                        web0_pl_value_t value,
                        const uint8_t** data,
                        size_t* len,
                        web0_pl_buf_pin_t* pin) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !data || !len || !pin || value == 0) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> bytes = LocalOfWord(value);
  if (bytes.IsEmpty() ||
      (!bytes->IsArrayBuffer() && !bytes->IsArrayBufferView())) {
    return WEB0_PL_ERR_ARG;
  }
  // A pin is a borrow that outlives the call: the same buffers the exclusive
  // borrow refuses are the ones JS or another thread may change under it.
  BufferBytes view;
  if (!BytesOf(bytes, /* writable= */ true, &view)) {
    return WEB0_PL_ERR_ARG;
  }
  const uint8_t* first = DataOf(view);
  const web0_pl_buf_pin_t id = self->buffer().Pin(std::move(view.store));
  if (id == 0) {
    return WEB0_PL_ERR_ARG;
  }
  *data = first;
  *len = view.len;
  *pin = id;
  return WEB0_PL_OK;
}

void BufUnpin(web0_pl_env_t env, web0_pl_buf_pin_t pin) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return;
  }
  self->buffer().Unpin(pin);
}

web0_pl_buf_live_t* BufLive(web0_pl_env_t env) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return nullptr;
  }
  return self->buffer().AcquireLive();
}

void BufLiveRelease(web0_pl_buf_live_t* live) {
  BufferTable::ReleaseLive(live);
}

int32_t BufLiveAlive(const web0_pl_buf_live_t* live) {
  return live && live->alive.load(std::memory_order_acquire) != 0 ? 1 : 0;
}

// The work of a plugin on a thread of the pool (0306): the thread has no env,
// no V8 and no call of the host, and the allocation of the plugin frees there
// once, after the work or in place of it (async_task.h).
web0_pl_status_t SpawnBlocking(web0_pl_env_t env,
                               const web0_pl_blocking_desc_t* desc) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !desc) {
    return WEB0_PL_ERR_ARG;
  }
  if (!Exact(*desc) || !desc->run) {
    return WEB0_PL_ERR_ARG;
  }
  // The local reference keeps the block alive while the pool may refuse the
  // task, and the closure takes a copy: the drop runs exactly once, on this
  // thread where the pool is gone, or on the thread of the pool.
  scoped_refptr<BlockingTask> task = base::MakeRefCounted<BlockingTask>(*desc);
  const bool posted = base::ThreadPool::PostTask(
      FROM_HERE, {base::TaskPriority::USER_VISIBLE, base::MayBlock()},
      base::BindOnce(&BlockingTask::Run, task));
  if (!posted) {
    // The pool takes no work: the block goes back to the plugin, which frees
    // it with the status, and this thread drops nothing.
    task->Abandon();
    return WEB0_PL_ERR_STATE;
  }
  return WEB0_PL_OK;
}

}  // namespace web0
