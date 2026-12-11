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

// The type a tag crosses as in the arguments of a fast call, none where the
// host keeps the slow entry for it. Only what marshals the same on both
// paths is here. An integer crosses with its range enforced: a value out of
// it falls back to the slow entry and its exception, where V8 would cut it
// to the width of the type. A bool (V8 takes the truth of any value), a
// string (the one byte string of V8 is Latin-1, not UTF-8) and a 64 bit
// integer (V8 cuts a BigInt to the width) stay with the slow entry, whose
// conversion is the one the SDK promises.
//
// V8 marks the flag of the range deprecated and asks the function to check
// the range itself. The fast entry of a plugin cannot: V8 cuts the value
// before the entry sees it. The check moves into the entry, where an integer
// crosses as a double, with a later card; until then the flag is the one way
// to keep the two paths the same.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
std::optional<v8::CTypeInfo> ArgOf(web0_pl_tag_t tag) {
  switch (tag) {
    case WEB0_PL_TAG_I32:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kInt32,
                           v8::CTypeInfo::Flags::kEnforceRangeBit);
    case WEB0_PL_TAG_U32:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kUint32,
                           v8::CTypeInfo::Flags::kEnforceRangeBit);
    case WEB0_PL_TAG_F64:
      return v8::CTypeInfo(v8::CTypeInfo::Type::kFloat64);
    default:
      return std::nullopt;
  }
}
#pragma clang diagnostic pop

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
  if (!desc || !fn) {
    return false;
  }
  // A method of a resource takes no fast entry on this host: the receiver of
  // it is a wrapper of V8, and unwrapping it goes through the host (a later
  // card moves it over). The SDK declares none, so one that does lies.
  if (method) {
    return false;
  }
  // The receiver and the options of the call are the least a fast entry
  // carries, so a signature without arguments has none, and neither the SDK
  // nor the host takes one. A descriptor of another shape lies.
  if (desc->argc == 0 || desc->argc > WEB0_PL_MAX_ARGS || !desc->arg_tag_li) {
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
  // The host answers the env of the call: without the entry of it, a fast
  // call would answer the default where an exception was due, so the host
  // binds none, and every call goes through the callback.
  if (PluginHostTable()->fast_env_of) {
    fn->c_fn = v8::CFunction(desc->fast_entry, &info->info);
    fn->fast_entry = desc->fast_entry;
  }
  return true;
}

}  // namespace web0
