#include "web0/plugin/plugin_env.h"

#include <array>
#include <string>
#include <string_view>
#include <vector>

#include "v8/include/v8-context.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-primitive.h"
#include "web0/plugin/callback.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"

namespace web0 {

// The callbacks and the channels (0308).

web0_pl_status_t ValueCall(web0_pl_env_t env,
                           const web0_pl_slot_t* fn,
                           const web0_pl_slot_t* recv,
                           const web0_pl_slot_t* arg_li,
                           uint32_t argc,
                           web0_pl_tag_t ret_tag,
                           web0_pl_slot_t* ret,
                           web0_pl_str_t* thrown_message) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !fn || !ret ||
      (argc != 0 && !arg_li) || argc > WEB0_PL_MAX_ARGS) {
    return WEB0_PL_ERR_ARG;
  }
  // The answer of a function of the page is a value a slot of an argument
  // takes: a wrapper, a borrow of the bytes and a future are made by the host,
  // not read from a slot. A tag past the ones of the ABI is no answer either.
  if (ret_tag < WEB0_PL_TAG_NONE || ret_tag > WEB0_PL_TAG_FN ||
      ret_tag == WEB0_PL_TAG_RES || ret_tag == WEB0_PL_TAG_BUF_MUT ||
      ret_tag == WEB0_PL_TAG_FUTURE) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Isolate* isolate = self->isolate();
  v8::Local<v8::Value> callee;
  if (!ValueFromSlot(env, *fn).ToLocal(&callee)) {
    return WEB0_PL_ERR_ARG;
  }
  if (!callee->IsFunction()) {
    ThrowType(isolate,
              WantText(Place::Return().text(), "function", TypeName(callee)));
    return WEB0_PL_THROW;
  }
  // A null `recv` is undefined, and so is an empty slot: the call of a plain
  // function.
  v8::Local<v8::Value> receiver = v8::Undefined(isolate);
  if (recv && recv->tag != WEB0_PL_TAG_NONE) {
    if (!ValueFromSlot(env, *recv).ToLocal(&receiver)) {
      return WEB0_PL_ERR_ARG;
    }
  }
  // The arguments of the call, on the stack: the ABI bounds them.
  std::array<v8::Local<v8::Value>, WEB0_PL_MAX_ARGS> arg_word_li;
  for (uint32_t at = 0; at < argc; ++at) {
    // The bytes of a WEB0_PL_TAG_BUF argument are copied into a value of the
    // call: the plugin may free its own before the function runs.
    if (!ValueFromSlot(env, UNSAFE_BUFFERS(arg_li[at])).ToLocal(&arg_word_li[at])) {
      return WEB0_PL_ERR_ARG;
    }
  }
  v8::Local<v8::Context> context = self->context();
  if (context.IsEmpty()) {
    return WEB0_PL_ERR_STATE;
  }
  v8::Local<v8::Value> result;
  bool called = true;
  bool caught = false;
  {
    v8::TryCatch try_catch(isolate);
    {
      v8::MicrotasksScope microtasks(context,
                                     v8::MicrotasksScope::kDoNotRunMicrotasks);
      called =
          callee.As<v8::Function>()
              ->Call(context, receiver, argc,
                     arg_word_li.data())
              .ToLocal(&result);
    }
    // The call ran arbitrary JavaScript: a callback may close the context, and
    // nothing of it is touched from here on.
    if (self->is_closed() || !isolate->IsCurrent()) {
      return WEB0_PL_ERR_STATE;
    }
    caught = try_catch.HasCaught();
    if (caught) {
      // The text of the exception, where the plugin asks for it: the bytes stay
      // in the list of the call, and an exception without one leaves the slot
      // empty. The exception itself is left pending on the env, where the entry
      // of the plugin returns WEB0_PL_THROW next.
      if (thrown_message) {
        *thrown_message = web0_pl_str_t{nullptr, 0};
        v8::Local<v8::Value> text_value = try_catch.Exception();
        const v8::Local<v8::Message> message = try_catch.Message();
        if (!message.IsEmpty()) {
          const v8::Local<v8::String> of_message = message->Get();
          if (!of_message.IsEmpty()) {
            text_value = of_message;
          }
        }
        if (!text_value.IsEmpty() && text_value->IsString()) {
          const std::string_view text =
              self->text().Add(isolate, text_value.As<v8::String>());
          if (!text.empty()) {
            *thrown_message =
                web0_pl_str_t{text.data(), static_cast<size_t>(text.size())};
          }
        }
      }
      try_catch.ReThrow();
    }
  }
  if (caught) {
    return WEB0_PL_THROW;
  }
  if (!called) {
    // V8 answered no value and threw nothing: the call failed, and the plugin
    // hears of it as an exception of the page. The throw is made here, past the
    // catch, so it reaches the call of the plugin.
    web0::ThrowError(isolate, "the call of the function failed");
    return WEB0_PL_THROW;
  }
  // Undefined and null are the empty slot of an answer.
  if (result.IsEmpty() || result->IsNullOrUndefined()) {
    *ret = NoneSlot();
    return WEB0_PL_OK;
  }
  if (!SlotFromValue(env, result, ret_tag, Place::Return(), ret)) {
    return WEB0_PL_THROW;
  }
  return WEB0_PL_OK;
}

// The descriptor of a channel call: one that carries the run and the drop of
// this ABI, and no other.
bool ChannelDescOkay(const web0_pl_channel_desc_t* desc) {
  return desc && Exact(*desc) && desc->run && desc->drop;
}

web0_pl_status_t ChannelNew(web0_pl_env_t env,
                            const web0_pl_slot_t* fn,
                            uint64_t* out_id) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed() || !fn || !out_id) {
    return WEB0_PL_ERR_ARG;
  }
  v8::Local<v8::Value> value;
  if (!ValueFromSlot(env, *fn).ToLocal(&value)) {
    return WEB0_PL_ERR_ARG;
  }
  if (!value->IsFunction()) {
    ThrowType(self->isolate(),
              WantText("the channel", "function", TypeName(value)));
    return WEB0_PL_THROW;
  }
  // The host keeps the function as a global of the context, and runs the calls
  // of the channel on its sequence (0308).
  v8::Global<v8::Function> global(self->isolate(), value.As<v8::Function>());
  const uint64_t id =
      self->channel().Add(std::move(global), self->runner());
  if (id == 0) {
    return WEB0_PL_ERR_ARG;
  }
  *out_id = id;
  return WEB0_PL_OK;
}

web0_pl_status_t ChannelCall(uint64_t id,
                             const web0_pl_channel_desc_t* desc,
                             web0_pl_waker_t waker) {
  if (!ChannelDescOkay(desc)) {
    return WEB0_PL_ERR_ARG;
  }
  return PostChannel(id, *desc, waker);
}

web0_pl_status_t ChannelEmit(uint64_t id,
                             const web0_pl_channel_desc_t* desc) {
  if (!ChannelDescOkay(desc)) {
    return WEB0_PL_ERR_ARG;
  }
  const web0_pl_waker_t no_waker = {0, nullptr};
  return PostChannel(id, *desc, no_waker);
}

void ChannelDrop(uint64_t id) {
  DropChannel(id);
}

}  // namespace web0
