#include "web0/plugin/fast_call.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/hash/hash.h"
#include "base/compiler_specific.h"
#include "base/no_destructor.h"
#include "v8/include/v8-fast-api-calls.h"
#include "web0/plugin/handle.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"

namespace web0 {

namespace {

// The type a tag crosses as in the arguments of a fast call, none where the
// host keeps the slow entry for it. Only what marshals the same on both
// paths is here. A 32 bit integer crosses as the double of the call site: the
// entry checks the integrality and the range the slow entry checks, and V8
// cuts nothing behind its back. A one byte string crosses as its Latin-1
// bytes, which the entry reads as the text of the page. A bool (V8 takes the
// truth of any value) and a 64 bit integer (V8 cuts a BigInt to the width)
// stay with the slow entry, whose conversion is the one the SDK promises.
std::optional<v8::CTypeInfo> ArgOf(web0_pl_tag_t tag) {
  switch (tag) {
    case WEB0_PL_TAG_I32:
    case WEB0_PL_TAG_U32:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kFloat64);
    case WEB0_PL_TAG_F64:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kFloat64);
    case WEB0_PL_TAG_STR:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kSeqOneByteString);
    default:
      return std::nullopt;
  }
}

// What an entry answers with: nothing, or a value of the kinds an argument
// crosses as.
std::optional<v8::CTypeInfo> RetOf(web0_pl_tag_t tag) {
  switch (tag) {
    case WEB0_PL_TAG_NONE:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kVoid);
    case WEB0_PL_TAG_I32:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kInt32);
    case WEB0_PL_TAG_U32:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kUint32);
    case WEB0_PL_TAG_F64:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kFloat64);
    default:
      return std::nullopt;
  }
}

// What V8 reads of one fast signature, built from the tags of a descriptor:
// the shape of the call, without the address of the entry. V8 caches the
// address the template of a function names, so the information and the array
// behind it live here for the process and never move.
struct FastInfo {
  FastInfo(std::vector<v8::CTypeInfo> arg_li, v8::CTypeInfo ret)
      : arg_li(std::move(arg_li)),
        ret(ret),
        // The arguments live in the vector from here on, and the information
        // reads them where they are.
        info(this->ret,
             static_cast<unsigned int>(this->arg_li.size()),
             this->arg_li.data(),
             v8::CFunctionInfo::Int64Representation::kBigInt) {}

  // The receiver of the call first, one argument per tag, the options of the
  // fast call last.
  std::vector<v8::CTypeInfo> arg_li;
  // What the entry answers with.
  v8::CTypeInfo ret;
  // What V8 reads of the call.
  v8::CFunctionInfo info;
};

// The answer of a fast signature: the tags of it in one fixed key, so the
// lookup of the process needs no vector and no tree.
struct FastKey {
  web0_pl_tag_t ret = WEB0_PL_TAG_NONE;
  uint32_t argc = 0;
  web0_pl_tag_t arg[WEB0_PL_MAX_ARGS] = {};

  bool operator==(const FastKey& other) const {
    if (ret != other.ret || argc != other.argc) {
      return false;
    }
    for (uint32_t at = 0; at < argc; ++at) {
      if (UNSAFE_BUFFERS(arg[at]) != UNSAFE_BUFFERS(other.arg[at])) {
        return false;
      }
    }
    return true;
  }

  template <typename H>
  friend H AbslHashValue(H h, const FastKey& key) {
    h = H::combine(std::move(h), key.ret, key.argc);
    for (uint32_t at = 0; at < key.argc; ++at) {
      h = H::combine(std::move(h), UNSAFE_BUFFERS(key.arg[at]));
    }
    return h;
  }
};

// The informations of the process, by the tags that describe them: the
// answer first, then the arguments, without the receiver and the options of
// the call, which every entry carries. Two functions of one signature share
// an entry of this table, and each keeps the address of its own entry: the
// binding of a function is its own. Written while a plugin registers its
// functions, under the lock of the loading, and read by the templates of the
// renderer afterwards.
using FastInfoLi =
    absl::flat_hash_map<FastKey, std::unique_ptr<FastInfo>>;

FastInfoLi& InfoLi() {
  static base::NoDestructor<FastInfoLi> info_li;
  return *info_li;
}

// The zero a method answers where the call cannot run: the page reads the
// exception of the isolate, not the value.
template <typename R>
R ZeroOf() {
  return R();
}

template <>
void ZeroOf<void>() {}

// The borrows a method takes through the host, given back when the call ends.
class MethodCall {
 public:
  MethodCall(PluginHandle& handle, size_t mark)
      : handle_(handle), mark_(mark) {}
  ~MethodCall() { handle_.LeaveCall(mark_); }
  MethodCall(const MethodCall&) = delete;
  MethodCall& operator=(const MethodCall&) = delete;

 private:
  PluginHandle& handle_;
  size_t mark_;
};

// The fast entry of a method: V8 hands the receiver as the first value, and
// the thunk reads the entry of the plugin behind the template data, gives the
// host the call to release its borrows, and hands the value word of the
// receiver over. The plugin entry finds the box behind it through the host,
// which checks the type of the wrapper and the borrows of the call.
template <typename R, typename... Args>
R MethodEntry(v8::Local<v8::Value> receiver,
              Args... args,
              v8::FastApiCallbackOptions& options) {
  v8::Isolate* isolate = options.isolate;
  v8::Local<v8::Context> context = isolate->GetCurrentContext();
  PluginContext* self = context.IsEmpty() ? nullptr : ContextOf(context);
  if (!self || self->is_closed() || options.data.IsEmpty() ||
      !options.data->IsValue() ||
      !options.data.As<v8::Value>()->IsExternal()) {
    ThrowError(isolate, "the plugin context is gone");
    return ZeroOf<R>();
  }
  auto* fn = static_cast<const PluginFunction*>(
      options.data.As<v8::Value>().As<v8::External>()->Value(
          v8::kExternalPointerTypeTagDefault));
  if (!fn || !fn->fast_entry) {
    ThrowError(isolate, "the method has no fast entry");
    return ZeroOf<R>();
  }
  PluginHandle& handle = self->handle();
  MethodCall call(handle, handle.EnterCall());
  using Entry = R (*)(void*, Args..., v8::FastApiCallbackOptions*);
  auto* entry = reinterpret_cast<Entry>(fn->fast_entry);
  void* word =
      reinterpret_cast<void*>(static_cast<uintptr_t>(ValueWord(receiver)));
  if constexpr (std::is_void_v<R>) {
    entry(word, args..., &options);
  } else {
    return entry(word, args..., &options);
  }
}

// One argument of a method fast call crosses as a double, and this names the
// type of the one at `I`.
template <typename T, size_t /*I*/>
using Decl = T;

template <typename R, size_t... I>
void* ThunkOf(std::index_sequence<I...>) {
  return reinterpret_cast<void*>(&MethodEntry<R, Decl<double, I>...>);
}

// The thunk of a method of `argc` scalar arguments, or null for a count no
// call carries.
template <typename R, size_t N>
void* ThunkAt(uint32_t argc) {
  if (argc == N) {
    return ThunkOf<R>(std::make_index_sequence<N>{});
  }
  if constexpr (N > 0) {
    return ThunkAt<R, N - 1>(argc);
  }
  return nullptr;
}

void* MethodThunkOf(web0_pl_tag_t ret, uint32_t argc) {
  switch (ret) {
    case WEB0_PL_TAG_I32:
      return ThunkAt<int32_t, WEB0_PL_MAX_ARGS>(argc);
    case WEB0_PL_TAG_U32:
      return ThunkAt<uint32_t, WEB0_PL_MAX_ARGS>(argc);
    case WEB0_PL_TAG_F64:
      return ThunkAt<double, WEB0_PL_MAX_ARGS>(argc);
    case WEB0_PL_TAG_NONE:
      return ThunkAt<void, WEB0_PL_MAX_ARGS>(argc);
    default:
      return nullptr;
  }
}

}  // namespace

web0_pl_env_t FastEnvOf(void* isolate) {
  auto* v8_isolate = static_cast<v8::Isolate*>(isolate);
  if (!v8_isolate) {
    return nullptr;
  }
  // The context under way is the one the call came from: the fast path runs
  // on the thread of it. Both reads touch no handle and no heap of V8.
  v8::Local<v8::Context> context = v8_isolate->GetCurrentContext();
  PluginContext* self = context.IsEmpty() ? nullptr : ContextOf(context);
  if (!self || self->is_closed()) {
    // The function outlived its context. The fast entry has no env to throw
    // from, so the host throws on the isolate of the call: Turboshaft reads
    // the exception slot and propagates it, without a second call of the
    // function and without the zero of the entry reaching the page.
    ThrowError(v8_isolate, "the plugin context is gone");
    return nullptr;
  }
  return self->env();
}

void FastOf(const web0_pl_fn_desc_t* desc, bool method, PluginFunction* fn) {
  // A method names its receiver in tag 0, and the receiver of the fast call is
  // the value V8 hands first: the tags after it are the ones of the signature.
  const uint32_t first = method ? 1 : 0;
  const uint32_t count = desc->argc - first;
  const std::optional<v8::CTypeInfo> ret = RetOf(desc->ret_tag);
  FastKey key;
  std::vector<v8::CTypeInfo> arg_li;
  if (ret) {
    arg_li.reserve(count + 2);
    arg_li.emplace_back(v8::CTypeInfo::Type::kV8Value);
    key.ret = desc->ret_tag;
    key.argc = count;
    for (uint32_t at = 0; at < count; ++at) {
      const web0_pl_tag_t tag = UNSAFE_BUFFERS(desc->arg_tag_li[first + at]);
      // The thunk of a method carries the scalars alone: a string is the slow
      // entry of the host, which reads its bytes.
      const std::optional<v8::CTypeInfo> type =
          method && tag == WEB0_PL_TAG_STR ? std::nullopt : ArgOf(tag);
      if (!type) {
        arg_li.clear();
        break;
      }
      UNSAFE_BUFFERS(key.arg[at]) = tag;
      arg_li.emplace_back(*type);
    }
  }
  // An empty table of arguments is a signature the host keeps slow: the
  // function registers with its slow entry alone. The SDK and the host may
  // disagree on what a fast call takes, and a page must not lose a function
  // over it.
  if (arg_li.empty()) {
    return;
  }
  // The options of the fast call are the last argument: the entry reads the
  // isolate of the call from them, and throws through it.
  arg_li.emplace_back(v8::CTypeInfo::kCallbackOptionsType);
  auto& info = InfoLi()[std::move(key)];
  if (!info) {
    info = std::make_unique<FastInfo>(std::move(arg_li), *ret);
  }
  // A method runs the thunk of its signature, which unwraps the receiver and
  // releases the borrows of the call; a function runs the entry of the plugin
  // itself.
  void* entry = method ? MethodThunkOf(desc->ret_tag, count) : desc->fast_entry;
  if (!entry) {
    return;
  }
  fn->c_fn = v8::CFunction(entry, &info->info);
  fn->fast_entry = desc->fast_entry;
}

}  // namespace web0
