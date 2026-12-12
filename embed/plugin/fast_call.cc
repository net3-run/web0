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

// The informations of the process, by the tags that describe them: the
// answer first, then the arguments, without the receiver and the options of
// the call, which every entry carries. Two functions of one signature share
// an entry of this table, and each keeps the address of its own entry: the
// binding of a function is its own. Written while a plugin registers its
// functions, under the lock of the loading, and read by the templates of the
// renderer afterwards.
using FastInfoLi =
    std::map<std::vector<web0_pl_tag_t>, std::unique_ptr<FastInfo>>;

FastInfoLi& InfoLi() {
  static base::NoDestructor<FastInfoLi> info_li;
  return *info_li;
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

bool FastOf(const web0_pl_fn_desc_t* desc, bool method, PluginFunction* fn) {
  // A method of a resource takes no fast entry on this host: the receiver of
  // it is a wrapper of V8, and unwrapping it goes through the host (a later
  // card moves it over). The SDK declares none, so one that does lies.
  if (method) {
    return false;
  }
  // The receiver and the options of the call are the least a fast entry
  // carries, so a signature without arguments has none, and neither the SDK
  // nor the host takes one. A descriptor of another shape lies.
  if (desc->argc == 0) {
    return false;
  }
  const std::optional<v8::CTypeInfo> ret = RetOf(desc->ret_tag);
  std::vector<v8::CTypeInfo> arg_li;
  std::vector<web0_pl_tag_t> key;
  if (ret) {
    arg_li.reserve(desc->argc + 2);
    arg_li.emplace_back(v8::CTypeInfo::Type::kV8Value);
    key.reserve(desc->argc + 1);
    key.push_back(desc->ret_tag);
    for (uint32_t at = 0; at < desc->argc; ++at) {
      const web0_pl_tag_t tag = UNSAFE_BUFFERS(desc->arg_tag_li[at]);
      const std::optional<v8::CTypeInfo> type = ArgOf(tag);
      if (!type) {
        arg_li.clear();
        break;
      }
      key.push_back(tag);
      arg_li.emplace_back(*type);
    }
  }
  // An empty table of arguments is a signature the host keeps slow: the
  // function registers with its slow entry alone. The SDK and the host may
  // disagree on what a fast call takes, and a page must not lose a function
  // over it.
  if (arg_li.empty()) {
    return true;
  }
  // The options of the fast call are the last argument: the entry reads the
  // isolate of the call from them, and throws through it.
  arg_li.emplace_back(v8::CTypeInfo::kCallbackOptionsType);
  auto& info = InfoLi()[std::move(key)];
  if (!info) {
    info = std::make_unique<FastInfo>(std::move(arg_li), *ret);
  }
  // The host answers the env of the call. The table of the process carries
  // the entry from its initialization on: a function of the tags the host
  // takes gets the binding of its own.
  fn->c_fn = v8::CFunction(desc->fast_entry, &info->info);
  fn->fast_entry = desc->fast_entry;
  return true;
}

}  // namespace web0
