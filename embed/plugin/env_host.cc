#include "web0/plugin/plugin_env.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/containers/span.h"
#include "base/no_destructor.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-primitive.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/status.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_op.h"
#include "web0/plugin/window_shape.h"

namespace web0 {

void ThrowError(web0_pl_env_t env,
                web0_pl_err_kind_t kind,
                const char* message,
                size_t message_len,
                const char* class_name,
                size_t class_name_len,
                int32_t code,
                int32_t has_code) {
  PluginContext* self = EnvContext(env);
  if (!self || self->is_closed()) {
    return;
  }
  v8::Isolate* isolate = self->isolate();
  const std::string_view text = TextOf(message, message_len);
  v8::Local<v8::String> text_of_message = StringOf(isolate, text);
  // A code and a class are properties the error wears; the prototype stays
  // the one of the class of `kind`, which carries the stack.
  const auto annotate = [&](v8::Local<v8::Value> error) {
    v8::Local<v8::Object> object = error.As<v8::Object>();
    if (has_code != 0) {
      static_cast<void>(object->Set(self->context(), StringOf(isolate, "code"),
                                     v8::Integer::New(isolate, code)));
    }
    if (class_name && class_name_len != 0) {
      static_cast<void>(object->Set(self->context(),
                                    StringOf(isolate, "name"),
                                    StringOf(isolate, TextOf(class_name,
                                                             class_name_len))));
    }
  };
  switch (kind) {
    case WEB0_PL_ERR_KIND_TYPE: {
      v8::Local<v8::Value> error =
          v8::Exception::TypeError(text_of_message);
      annotate(error);
      isolate->ThrowException(error);
      return;
    }
    case WEB0_PL_ERR_KIND_RANGE: {
      v8::Local<v8::Value> error =
          v8::Exception::RangeError(text_of_message);
      annotate(error);
      isolate->ThrowException(error);
      return;
    }
    case WEB0_PL_ERR_KIND_CUSTOM:
    case WEB0_PL_ERR_KIND_ERROR:
    default: {
      v8::Local<v8::Value> error = v8::Exception::Error(text_of_message);
      annotate(error);
      isolate->ThrowException(error);
      return;
    }
  }
}

// The windows and the UI thread (1302). The entry reads the identity of the
// context and hands the call to the host service, which posts it to the UI
// thread and wakes the plugin when the result is there.

// The text of a span, empty for none.
std::string TextOfSpan(web0_pl_str_t span) {
  return std::string(TextOf(span.data, span.len));
}

// The context of an env, where it is live.
PluginContext* LiveContext(web0_pl_env_t env) {
  PluginContext* self = EnvContext(env);
  return self && !self->is_closed() && self->host_id() != 0 ? self : nullptr;
}

HostRect RectOf(const web0_pl_rect_t& rect) {
  return HostRect{rect.x, rect.y, rect.width, rect.height};
}

// Starts a window operation. The identity of the caller is the one of the
// context, which the service reads from its registration.
web0_pl_status_t StartWindowOp(PluginContext* self,
                               WindowOp op,
                               const web0_pl_call_t* call,
                               web0_pl_call_token_t* out_token) {
  return HostService::Get().StartOp(self->host_id(), std::move(op), call,
                                    out_token);
}

web0_pl_status_t CallerGet(web0_pl_env_t env, web0_pl_caller_t* out) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  if (!Exact(*out)) {
    return WEB0_PL_ERR_ABI;
  }
  HostCaller caller;
  if (!HostService::Get().CallerOf(self->host_id(), &caller)) {
    return WEB0_PL_ERR_STATE;
  }
  // The origin is borrowed for the call: the thread keeps the bytes the
  // plugin reads after this entry returns. The holder has no destructor, so a
  // thread exit runs none; the bytes are reused by the next call of the
  // thread.
  static thread_local base::NoDestructor<std::string> origin;
  *origin = std::move(caller.origin);
  out->abi_version = WEB0_PL_ABI_VERSION;
  out->struct_size = sizeof(web0_pl_caller_t);
  out->kind = static_cast<int32_t>(caller.kind);
  out->window_id = caller.window_id;
  out->context = caller.context;
  out->token_hi = caller.token_hi;
  out->token_lo = caller.token_lo;
  out->origin = web0_pl_str_t{origin->c_str(), origin->size()};
  return WEB0_PL_OK;
}

web0_pl_status_t WindowCap(web0_pl_env_t env, uint32_t* out) {
  if (!LiveContext(env)) {
    return WEB0_PL_ERR_STATE;
  }
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  *out = HostService::Get().Capabilities();
  return WEB0_PL_OK;
}

// The ask of a create, from the options of the call.
bool ReadCreateOptions(const web0_pl_window_options_t& options, WindowOp* op) {
  if ((options.trust != WEB0_PL_TRUST_APP &&
       options.trust != WEB0_PL_TRUST_WEB) ||
      (options.nav != WEB0_PL_NAV_EXTERNAL &&
       options.nav != WEB0_PL_NAV_DENY && options.nav != WEB0_PL_NAV_ALLOW) ||
      options.mode < WEB0_PL_MODE_NORMAL ||
      options.mode > WEB0_PL_MODE_FULLSCREEN ||
      !ShapeBitsKnown(options.shape, options.shape_have)) {
    return false;
  }
  op->kind = WindowOpKind::kCreate;
  op->url = TextOfSpan(options.url);
  op->bounds = RectOf(options.bounds);
  op->trust = options.trust;
  op->nav = options.nav;
  op->shape = options.shape;
  op->shape_have = options.shape_have;
  op->cap = options.cap;
  op->mode = options.mode;
  op->limit = HostRect{options.min_width, options.min_height, options.max_width,
                       options.max_height};
  op->origin = HostRect{options.x, options.y, 0, 0};
  op->origin_have = options.center == 0;
  op->center = options.center != 0;
  op->window_title = TextOfSpan(options.title);
  op->background = options.background;
  op->background_have = options.has_background != 0;
  op->skip_taskbar = options.skip_taskbar != 0;
  op->show = options.show != 0;
  op->parent = options.parent;
  return true;
}

// The subscription of a context to the events of a window: it answers at
// once, with no token and no call of the UI thread.
web0_pl_status_t WindowOn(PluginContext* self,
                          const web0_pl_window_op_t& raw,
                          web0_pl_call_token_t* out_token) {
  const auto& on = raw.u.on;
  if (!on.out_subscription || !on.cb) {
    return WEB0_PL_ERR_ARG;
  }
  *out_token = 0;
  HostEventCallback entry;
  entry.data = on.data;
  entry.call = on.cb;
  entry.drop = on.drop;
  return HostService::Get().Subscribe(self->host_id(), raw.window_id,
                                      on.kind_mask, entry, on.out_subscription);
}

web0_pl_status_t WindowOff(PluginContext* self,
                           const web0_pl_window_op_t& raw) {
  HostService::Get().Unsubscribe(self->host_id(), raw.u.subscription);
  return WEB0_PL_OK;
}

// The one entry of every window operation: the kind names the member of the
// union the call read, and the operation travels to the UI thread.
web0_pl_status_t WindowOpEntry(web0_pl_env_t env,
                               const web0_pl_window_op_t* raw,
                               const web0_pl_call_t* call,
                               web0_pl_call_token_t* out_token) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!raw || !out_token) {
    return WEB0_PL_ERR_ARG;
  }
  if (!Exact(*raw)) {
    return WEB0_PL_ERR_ABI;
  }
  switch (raw->kind) {
    case WEB0_PL_WIN_ON:
      return WindowOn(self, *raw, out_token);
    case WEB0_PL_WIN_OFF:
      return WindowOff(self, *raw);
    default:
      break;
  }
  WindowOp op;
  op.window_id = raw->window_id;
  switch (raw->kind) {
    case WEB0_PL_WIN_CREATE: {
      const web0_pl_window_options_t* options = raw->u.options;
      if (!options) {
        return WEB0_PL_ERR_ARG;
      }
      if (!Exact(*options)) {
        return WEB0_PL_ERR_ABI;
      }
      if (!ReadCreateOptions(*options, &op)) {
        return WEB0_PL_ERR_ARG;
      }
      break;
    }
    case WEB0_PL_WIN_CLOSE:
      op.kind = WindowOpKind::kClose;
      break;
    case WEB0_PL_WIN_SHOW:
      op.kind = WindowOpKind::kShow;
      break;
    case WEB0_PL_WIN_HIDE:
      op.kind = WindowOpKind::kHide;
      break;
    case WEB0_PL_WIN_BOUNDS_GET:
      op.kind = WindowOpKind::kBoundsGet;
      break;
    case WEB0_PL_WIN_BOUNDS_SET: {
      const web0_pl_rect_t* bounds = raw->u.change.bounds;
      if (!bounds) {
        return WEB0_PL_ERR_ARG;
      }
      op.kind = WindowOpKind::kBoundsSet;
      op.bounds = RectOf(*bounds);
      break;
    }
    case WEB0_PL_WIN_MOVE:
      op.kind = WindowOpKind::kMove;
      op.bounds.x = raw->u.move.x;
      op.bounds.y = raw->u.move.y;
      break;
    case WEB0_PL_WIN_DRAG:
      op.kind = WindowOpKind::kDrag;
      break;
    case WEB0_PL_WIN_IGNORE_MOUSE:
      op.kind = WindowOpKind::kIgnoreMouse;
      op.ignore_mouse = raw->u.ignore_mouse.ignore != 0;
      op.forward_mouse = raw->u.ignore_mouse.forward != 0;
      break;
    case WEB0_PL_WIN_SHAPE_SET:
      op.kind = WindowOpKind::kShapeSet;
      op.shape = raw->u.shape.bits;
      op.shape_have = raw->u.shape.have;
      break;
    case WEB0_PL_WIN_TITLE_GET:
      op.kind = WindowOpKind::kTitleGet;
      break;
    case WEB0_PL_WIN_TITLE_SET:
      op.kind = WindowOpKind::kTitleSet;
      op.title = TextOfSpan(raw->u.title);
      break;
    case WEB0_PL_WIN_FOCUS:
      op.kind = WindowOpKind::kFocus;
      break;
    case WEB0_PL_WIN_MINIMIZE:
      op.kind = WindowOpKind::kMinimize;
      break;
    case WEB0_PL_WIN_MAXIMIZE:
      op.kind = WindowOpKind::kMaximize;
      break;
    case WEB0_PL_WIN_RESTORE:
      op.kind = WindowOpKind::kRestore;
      break;
    case WEB0_PL_WIN_SET: {
      const web0_pl_window_change_t& change = raw->u.change;
      if (!ShapeBitsKnown(change.shape, change.shape_have)) {
        return WEB0_PL_ERR_ARG;
      }
      op.kind = WindowOpKind::kSet;
      op.shape = change.shape;
      op.shape_have = change.shape_have;
      if (change.bounds) {
        op.bounds = RectOf(*change.bounds);
        // The ABI names the whole rectangle: every edge of it is written.
        op.bounds_have = kEdgeAll;
      }
      if (change.title && change.title->data) {
        op.title = TextOfSpan(*change.title);
        op.title_have = true;
      }
      break;
    }
    case WEB0_PL_WIN_ON:
    case WEB0_PL_WIN_OFF:
      return WEB0_PL_ERR_ARG;
  }
  return StartWindowOp(self, std::move(op), call, out_token);
}

web0_pl_status_t UiPost(web0_pl_env_t env,
                        const web0_pl_ui_task_t* task,
                        const web0_pl_call_t* call,
                        web0_pl_call_token_t* out_token) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!task || !out_token) {
    return WEB0_PL_ERR_ARG;
  }
  return HostService::Get().PostUiTask(self->host_id(), *task, call, out_token);
}

web0_pl_status_t CallTake(web0_pl_env_t env,
                          web0_pl_call_token_t token,
                          web0_pl_result_t* out) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return WEB0_PL_ERR_STATE;
  }
  if (!out) {
    return WEB0_PL_ERR_ARG;
  }
  if (!Exact(*out)) {
    return WEB0_PL_ERR_ABI;
  }
  // The slow path of the SDK takes one token, through the one critical
  // section of the batch take (2505).
  std::vector<HostService::ReadyCall> taken_li =
      HostService::Get().TakeReadyCalls(self->host_id(),
                                        base::span_from_ref(token));
  if (taken_li.empty()) {
    return WEB0_PL_PENDING;
  }
  if (taken_li.front().status != WEB0_PL_OK) {
    return taken_li.front().status;
  }
  const HostResult& result = taken_li.front().result;
  // `message` is borrowed for this call: the thread keeps the bytes the plugin
  // reads after the entry returns. The holder has no destructor, so a thread
  // exit runs none.
  static thread_local base::NoDestructor<std::string> message;
  *message = std::move(result.message);
  out->abi_version = WEB0_PL_ABI_VERSION;
  out->struct_size = sizeof(web0_pl_result_t);
  out->status = result.status;
  out->code = result.code;
  out->window_id = result.window_id;
  out->generation = result.generation;
  out->cap = result.cap;
  out->subscription = result.subscription;
  out->state.bounds = {result.state.bounds.x, result.state.bounds.y,
                       result.state.bounds.width, result.state.bounds.height};
  out->state.show = result.state.show;
  out->state.on_top = result.state.on_top;
  out->state.focused = result.state.focused;
  out->message = web0_pl_str_t{message->c_str(), message->size()};
  return WEB0_PL_OK;
}

void CallCancel(web0_pl_env_t env, web0_pl_call_token_t token) {
  PluginContext* self = LiveContext(env);
  if (!self) {
    return;
  }
  HostService::Get().CancelCall(self->host_id(), token);
}

}  // namespace web0
