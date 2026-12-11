#include "web0/plugin/fast_call.h"

#include <map>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include "base/compiler_specific.h"
#include "base/no_destructor.h"
#include "v8/include/v8-fast-api-calls.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/plugin_host.h"

namespace web0 {

namespace {

// The type of the fast call one tag crosses as, none where the host takes no
// fast call of it. The 64 bit integers of the tags cross as the BigInt of JS,
// the same shape the slow path marshals them by.
std::optional<v8::CTypeInfo::Type> TypeOf(web0_pl_tag_t tag) {
  switch (tag) {
    case WEB0_PL_TAG_BOOL:
      return v8::CTypeInfo::Type::kBool;
    case WEB0_PL_TAG_I32:
      return v8::CTypeInfo::Type::kInt32;
    case WEB0_PL_TAG_U32:
      return v8::CTypeInfo::Type::kUint32;
    case WEB0_PL_TAG_I64:
      return v8::CTypeInfo::Type::kInt64;
    case WEB0_PL_TAG_U64:
      return v8::CTypeInfo::Type::kUint64;
    case WEB0_PL_TAG_F64:
      return v8::CTypeInfo::Type::kFloat64;
    case WEB0_PL_TAG_STR:
      return v8::CTypeInfo::Type::kSeqOneByteString;
    default:
      return std::nullopt;
  }
}

// The signature of one fast entry, built from the tags of a descriptor. V8
// caches the address the template of a function names, so the information of
// the call and the arrays behind it live here for the process: a signature
// may not move once it is built.
struct FastSignature {
  FastSignature(std::vector<v8::CTypeInfo> arg_li,
                v8::CTypeInfo ret,
                const void* address)
      : arg_li(std::move(arg_li)),
        ret(ret),
        // The arguments live in the vector from here on, and the information
        // reads them where they are.
        info(this->ret,
             static_cast<unsigned int>(this->arg_li.size()),
             this->arg_li.data(),
             v8::CFunctionInfo::Int64Representation::kBigInt),
        c_fn(address, &info) {}

  // The receiver of the call first, one argument per tag, the options of the
  // fast call last.
  std::vector<v8::CTypeInfo> arg_li;
  // What the entry answers with.
  v8::CTypeInfo ret;
  // The information V8 reads for the call.
  v8::CFunctionInfo info;
  // The binding of the entry and its information, as the template takes it.
  v8::CFunction c_fn;
};

// The signatures of the process, by the tags that describe them: the answer
// first, then the arguments, without the receiver and the options of the
// call, which every entry carries. Written while a plugin loads, read by the
// templates of the renderer afterwards, and never moved.
using FastSignatureLi =
    std::map<std::vector<web0_pl_tag_t>, std::unique_ptr<FastSignature>>;

FastSignatureLi& SignatureLi() {
  static base::NoDestructor<FastSignatureLi> signature_li;
  return *signature_li;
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
  if (context.IsEmpty()) {
    return nullptr;
  }
  PluginContext* self = ContextOf(context);
  if (!self || self->is_closed()) {
    return nullptr;
  }
  return self->env();
}

bool FastOf(const web0_pl_fn_desc_t* desc, bool method, PluginFunction* fn) {
  if (!desc || !fn || !desc->fast_entry) {
    return false;
  }
  // A method of a resource takes no fast entry on this host: the receiver of
  // it is a wrapper of V8, and unwrapping it goes through the host (a later
  // card moves it over).
  if (method) {
    return false;
  }
  // The receiver and the options of the call are the least a fast entry
  // carries, so a signature without arguments has none, and neither the SDK
  // nor the host takes one.
  if (desc->argc == 0 || desc->argc > WEB0_PL_MAX_ARGS || !desc->arg_tag_li) {
    return false;
  }
  const std::optional<v8::CTypeInfo::Type> ret =
      desc->ret_tag == WEB0_PL_TAG_NONE
          ? std::optional(v8::CTypeInfo::Type::kVoid)
          : TypeOf(desc->ret_tag);
  if (!ret) {
    return false;
  }
  // The signature, without the receiver and the options of the call, which
  // every entry carries: two descriptors of one signature bind to one entry
  // of information.
  std::vector<web0_pl_tag_t> key;
  key.reserve(desc->argc + 1);
  key.push_back(desc->ret_tag);
  std::vector<v8::CTypeInfo> arg_li;
  arg_li.reserve(desc->argc + 2);
  arg_li.emplace_back(v8::CTypeInfo::Type::kV8Value);
  for (uint32_t at = 0; at < desc->argc; ++at) {
    const web0_pl_tag_t tag = UNSAFE_BUFFERS(desc->arg_tag_li[at]);
    const std::optional<v8::CTypeInfo::Type> type = TypeOf(tag);
    if (!type) {
      return false;
    }
    key.push_back(tag);
    arg_li.emplace_back(*type);
  }
  // The options of the fast call are the last argument: the entry reads the
  // isolate of the call from them, and throws through it.
  arg_li.emplace_back(v8::CTypeInfo::kCallbackOptionsType);
  auto& signature = SignatureLi()[std::move(key)];
  if (!signature) {
    signature =
        std::make_unique<FastSignature>(std::move(arg_li), *ret, desc->fast_entry);
  }
  fn->fast_entry = desc->fast_entry;
  // The host answers the env of the call: without the entry of it, a fast
  // call would answer the default where an exception was due, so the host
  // binds none, and every call goes through the callback.
  fn->c_fn = PluginHostTable()->fast_env_of ? &signature->c_fn : nullptr;
  return true;
}

}  // namespace web0
