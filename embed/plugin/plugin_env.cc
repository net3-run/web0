#include "web0/plugin/plugin_env.h"

#include <cstddef>
#include <cstdint>
#include <string_view>

#include "web0/plugin/fast_call.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_host.h"

namespace web0 {

uint32_t KeyIntern(web0_pl_env_t env, const char* key, size_t len) {
  if (!EnvContext(env) || !key || len == 0) {
    return 0;
  }
  return InternKey(std::string_view(key, len));
}

web0_pl_status_t AddMethod(const web0_pl_host_t* /* host */,
                           const void* type_id,
                           const web0_pl_fn_desc_t* desc) {
  return PluginHost::Get().RegisterMethod(type_id, desc);
}

web0_pl_status_t AddFn(const web0_pl_host_t* /* host */,
                       const web0_pl_fn_desc_t* desc) {
  return PluginHost::Get().RegisterFn(desc);
}
web0_pl_status_t AddObj(const web0_pl_host_t* /* host */,
                        const web0_pl_obj_desc_t* desc) {
  return PluginHost::Get().RegisterObj(desc);
}

web0_pl_status_t KeepAliveAdd(web0_pl_env_t env) {
  PluginContext* context = EnvContext(env);
  if (!context) {
    return WEB0_PL_ERR_ARG;
  }
  return HostService::Get().KeepAliveAdd(context->host_id());
}

web0_pl_status_t KeepAliveRelease(web0_pl_env_t env) {
  PluginContext* context = EnvContext(env);
  if (!context) {
    return WEB0_PL_ERR_ARG;
  }
  return HostService::Get().KeepAliveRelease(context->host_id());
}

const web0_pl_host_t* PluginHostTable() {
  // Designated: a field the header moved, or one the table leaves out, is a
  // compile error, not a table that is silently off by one entry.
  static const web0_pl_host_t table = {
      .abi_version = WEB0_PL_ABI_VERSION,
      .struct_size = sizeof(web0_pl_host_t),
      .add_fn = &AddFn,
      .add_obj = &AddObj,
      .key_intern = &KeyIntern,
      .obj_new = &ObjNew,
      .obj_get = &ObjGet,
      .obj_set = &ObjSet,
      .arr_new = &ArrNew,
      .arr_get = &ArrGet,
      .arr_set = &ArrSet,
      .arr_get_batch = &ArrGetBatch,
      .arr_set_batch = &ArrSetBatch,
      .throw_error = &ThrowError,
      .own_new = &OwnNew,
      .own_take = &OwnTake,
      .borrow = &BorrowAt,
      .attach = &Attach,
      .attached = &Attached,
      .keep = &Keep,
      .kept = &Kept,
      .drop_keep = &DropKeep,
      .weak_ref = &WeakRef,
      .weak_get = &WeakGet,
      .drop_weak = &DropWeak,
      .create_fn = &CreateFn,
      .buf_alloc = &BufAlloc,
      .buf_commit = &BufCommit,
      .buf_abort = &BufAbort,
      .buf_new = &BufNew,
      .buf_pin = &BufPin,
      .buf_unpin = &BufUnpin,
      .buf_live = &BufLive,
      .buf_live_release = &BufLiveRelease,
      .buf_live_alive = &BufLiveAlive,
      .spawn_blocking = &SpawnBlocking,
      .caller_get = &CallerGet,
      .window_cap = &WindowCap,
      .window_op = &WindowOpEntry,
      .ui_post = &UiPost,
      .call_take = &CallTake,
      .call_cancel = &CallCancel,
      .value_call = &ValueCall,
      .channel_new = &ChannelNew,
      .channel_call = &ChannelCall,
      .channel_emit = &ChannelEmit,
      .channel_drop = &ChannelDrop,
      .add_method = &AddMethod,
      .fast_env_of = &FastEnvOf,
      .keep_alive_add = &KeepAliveAdd,
      .keep_alive_release = &KeepAliveRelease,
    };
  return &table;
}

}  // namespace web0
