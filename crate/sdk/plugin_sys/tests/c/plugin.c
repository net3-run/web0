// A plugin in C99: every part of the ABI of card 0301 in the smallest use.
// `tests/layout.rs` builds it into a library and runs it as a host.

#include "web0_plugin.h"

static const web0_pl_tag_t ADD_TAG_LI[] = {WEB0_PL_TAG_U32, WEB0_PL_TAG_U32};
static const char* const ADD_NAME_LI[] = {"lhs", "rhs"};

static web0_pl_status_t add(web0_pl_env_t env,
                            const web0_pl_slot_t* arg_li,
                            uint32_t argc,
                            web0_pl_slot_t* ret) {
  (void)env;
  (void)argc;
  ret->tag = WEB0_PL_TAG_U32;
  ret->u.u32 = arg_li[0].u.u32 + arg_li[1].u.u32;
  return WEB0_PL_OK;
}

static const web0_pl_fn_desc_t ADD = {
    WEB0_PL_ABI_VERSION, sizeof(web0_pl_fn_desc_t),
    "add",               ADD_TAG_LI,
    2,                   WEB0_PL_TAG_U32,
    add,                 ADD_NAME_LI,
    0 /* no fast entry */};

// The address of a static tells the type apart in the process.
static const web0_pl_obj_desc_t POINT = {
    WEB0_PL_ABI_VERSION, sizeof(web0_pl_obj_desc_t),
    ADD_TAG_LI,          "point",
    0};

static web0_pl_status_t register_api(const web0_pl_host_t* host) {
  web0_pl_status_t status = host->add_fn(host, &ADD);
  if (status != WEB0_PL_OK)
    return status;
  return host->add_obj(host, &POINT);
}

static web0_pl_status_t created(web0_pl_env_t env) {
  (void)env;
  return WEB0_PL_OK;
}

static void destroyed(web0_pl_env_t env) {
  (void)env;
}

WEB0_PL_EXPORT int web0_plugin_main(const web0_pl_host_t* host,
                                    web0_pl_plugin_t* out) {
  const uint32_t size = out->struct_size;
  if (WEB0_PL_ABI_MAJOR(host->abi_version) !=
      WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION))
    return WEB0_PL_ERR_ABI;
  // The fields the plugin needs of the host.
  if (host->struct_size < WEB0_PL_FIELD_END(web0_pl_host_t, add_obj))
    return WEB0_PL_ERR_ABI;
  // The fields the host needs of the plugin: the name, and the registration it
  // calls. A table shorter than either is an ABI this plugin cannot answer.
  if (size < WEB0_PL_FIELD_END(web0_pl_plugin_t, register_fn))
    return WEB0_PL_ERR_ABI;
  out->abi_version = WEB0_PL_ABI_VERSION;
  out->plugin_name = "cdemo";
  out->register_fn = register_api;
  if (size >= WEB0_PL_FIELD_END(web0_pl_plugin_t, context_destroyed)) {
    out->context_created = created;
    out->context_destroyed = destroyed;
  }
  out->struct_size =
      size < sizeof(web0_pl_plugin_t) ? size : sizeof(web0_pl_plugin_t);
  return WEB0_PL_OK;
}
