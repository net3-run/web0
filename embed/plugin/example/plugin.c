// A plugin of the tests: one function that adds two integers, one that greets
// a string, one that answers a buffer, one that answers a future, and a
// resource type. It uses nothing of the client but the table the host hands it.

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "web0/include/web0_plugin.h"

static web0_pl_status_t add(web0_pl_env_t /* env */,
                            const web0_pl_slot_t* arg_li,
                            uint32_t argc,
                            web0_pl_slot_t* ret) {
  if (argc != 2) {
    return WEB0_PL_ERR_ARG;
  }
  ret->tag = WEB0_PL_TAG_I32;
  ret->u.i32 = arg_li[0].u.i32 + arg_li[1].u.i32;
  return WEB0_PL_OK;
}

static web0_pl_status_t greet(web0_pl_env_t /* env */,
                              const web0_pl_slot_t* arg_li,
                              uint32_t argc,
                              web0_pl_slot_t* ret) {
  static _Thread_local char out[256];
  if (argc != 1) {
    return WEB0_PL_ERR_ARG;
  }
  const uint32_t len =
      arg_li[0].u.str.len < sizeof(out) - 7 ? (uint32_t)arg_li[0].u.str.len
                                            : (uint32_t)sizeof(out) - 7;
  memcpy(out, "hello, ", 7);
  memcpy(out + 7, arg_li[0].u.str.data, len);
  ret->tag = WEB0_PL_TAG_STR;
  ret->u.str.data = out;
  ret->u.str.len = 7 + len;
  return WEB0_PL_OK;
}

static const web0_pl_tag_t add_arg_li[] = {WEB0_PL_TAG_I32, WEB0_PL_TAG_I32};
static const char* const add_name_li[] = {"a", "b"};
static const web0_pl_tag_t greet_arg_li[] = {WEB0_PL_TAG_STR};
static const char* const greet_name_li[] = {"who"};
// A function that writes the bytes of JS in place (0305): the host refuses the
// descriptor of a plugin from before the tag, which is why it registers one.
static const web0_pl_tag_t fill_arg_li[] = {WEB0_PL_TAG_BUF_MUT, WEB0_PL_TAG_U32};
static const char* const fill_name_li[] = {"bytes", "value"};
static const web0_pl_tag_t later_arg_li[] = {WEB0_PL_TAG_U32};
static const char* const later_name_li[] = {"n"};

static web0_pl_status_t fill(web0_pl_env_t /* env */,
                             const web0_pl_slot_t* arg_li,
                             uint32_t argc,
                             web0_pl_slot_t* ret) {
  if (argc != 2) {
    return WEB0_PL_ERR_ARG;
  }
  const uint8_t value = (uint8_t)arg_li[1].u.u32;
  for (size_t at = 0; at < arg_li[0].u.buf.len; ++at) {
    ((uint8_t*)arg_li[0].u.buf.data)[at] = value;
  }
  ret->tag = WEB0_PL_TAG_U32;
  ret->u.u32 = (uint32_t)arg_li[0].u.buf.len;
  return WEB0_PL_OK;
}

// A function that answers a future (0306): the poll is ready on its first call,
// so the host makes the Promise without a task. The allocation of the future is
// the one the host frees with its drop.
typedef struct later_future {
  web0_pl_future_t head;
  uint32_t value;
} later_future;

static web0_pl_status_t later_poll(web0_pl_env_t /* env */,
                                   void* data,
                                   web0_pl_waker_t /* waker */,
                                   web0_pl_slot_t* ret) {
  const later_future* future = (const later_future*)data;
  ret->tag = WEB0_PL_TAG_U32;
  ret->u.u32 = future->value;
  return WEB0_PL_OK;
}

static void later_free(void* data) {
  free(data);
}

static web0_pl_status_t later(web0_pl_env_t /* env */,
                              const web0_pl_slot_t* arg_li,
                              uint32_t argc,
                              web0_pl_slot_t* ret) {
  later_future* future = (later_future*)calloc(1, sizeof(*future));
  if (!future) {
    return WEB0_PL_ERR_ARG;
  }
  future->value = argc == 0 ? 0 : arg_li[0].u.u32;
  future->head.abi_version = WEB0_PL_ABI_VERSION;
  future->head.struct_size = sizeof(web0_pl_future_t);
  future->head.data = future;
  future->head.poll = later_poll;
  future->head.drop = later_free;
  ret->tag = WEB0_PL_TAG_FUTURE;
  ret->u.fut = &future->head;
  return WEB0_PL_OK;
}

// A resource type of the test plugin: the address of the descriptor names it in
// the process, and the host drops a box of it with this drop.
static void drop_point(void* point) {
  (void)point;
}
static const web0_pl_obj_desc_t point_desc = {
    WEB0_PL_ABI_VERSION, sizeof(web0_pl_obj_desc_t),
    add_arg_li,          "point",
    drop_point};

// The method of the type (0308): the receiver is arg 0, and the argument of the
// call comes after it.
static const web0_pl_tag_t point_move_arg_li[] = {WEB0_PL_TAG_RES,
                                                  WEB0_PL_TAG_U32};
static const char* const point_move_name_li[] = {"self", "dx"};

static web0_pl_status_t point_move(web0_pl_env_t /* env */,
                                   const web0_pl_slot_t* arg_li,
                                   uint32_t argc,
                                   web0_pl_slot_t* ret) {
  if (argc != 2) {
    return WEB0_PL_ERR_ARG;
  }
  ret->tag = WEB0_PL_TAG_U32;
  ret->u.u32 = arg_li[1].u.u32;
  return WEB0_PL_OK;
}

static web0_pl_status_t register_all(const web0_pl_host_t* host) {
  if (!host ||
      WEB0_PL_ABI_MAJOR(host->abi_version) !=
          WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION) ||
      host->struct_size < WEB0_PL_FIELD_END(web0_pl_host_t, add_obj)) {
    return WEB0_PL_ERR_ABI;
  }
  const web0_pl_fn_desc_t add_desc = {
      WEB0_PL_ABI_VERSION, sizeof(web0_pl_fn_desc_t), "add", add_arg_li, 2,
      WEB0_PL_TAG_I32, add, add_name_li};
  const web0_pl_fn_desc_t greet_desc = {
      WEB0_PL_ABI_VERSION, sizeof(web0_pl_fn_desc_t), "greet", greet_arg_li, 1,
      WEB0_PL_TAG_STR, greet, greet_name_li};
  // A buffer to write crosses as an argument (0305).
  const web0_pl_fn_desc_t fill_desc = {
      WEB0_PL_ABI_VERSION, sizeof(web0_pl_fn_desc_t), "fill", fill_arg_li, 2,
      WEB0_PL_TAG_U32, fill, fill_name_li};
  // A function answers a future (0306): the host makes the Promise and polls it.
  const web0_pl_fn_desc_t later_desc = {
      WEB0_PL_ABI_VERSION, sizeof(web0_pl_fn_desc_t), "later", later_arg_li, 1,
      WEB0_PL_TAG_FUTURE, later, later_name_li};
  // A descriptor of an older plugin: its table ends before the names, which
  // the host must leave alone however the memory behind it looks.
  const web0_pl_fn_desc_t short_desc = {
      .abi_version = WEB0_PL_ABI_VERSION,
      .struct_size = WEB0_PL_FIELD_END(web0_pl_fn_desc_t, entry),
      .name = "short",
      .arg_tag_li = add_arg_li,
      .argc = 2,
      .ret_tag = WEB0_PL_TAG_I32,
      .entry = add,
      .arg_name_li = add_name_li,
  };
  if (host->add_fn(host, &add_desc) != WEB0_PL_OK) {
    return WEB0_PL_ERR_ARG;
  }
  if (host->add_fn(host, &greet_desc) != WEB0_PL_OK) {
    return WEB0_PL_ERR_ARG;
  }
  if (host->add_fn(host, &fill_desc) != WEB0_PL_OK) {
    return WEB0_PL_ERR_ARG;
  }
  if (host->add_fn(host, &short_desc) != WEB0_PL_OK) {
    return WEB0_PL_ERR_ARG;
  }
  if (host->add_fn(host, &later_desc) != WEB0_PL_OK) {
    return WEB0_PL_ERR_ARG;
  }
  if (host->add_obj(host, &point_desc) != WEB0_PL_OK) {
    return WEB0_PL_ERR_ARG;
  }
  // The same type twice is a refusal of the host, and the plugin goes on.
  if (host->add_obj(host, &point_desc) != WEB0_PL_ERR_ARG) {
    return WEB0_PL_ERR_ARG;
  }
  // The methods of a type are a group of 0308: a host that ends before them is
  // one the plugin registers its functions with, and no method (0308).
  if (host->struct_size >= WEB0_PL_FIELD_END(web0_pl_host_t, add_method)) {
    const web0_pl_fn_desc_t move_desc = {
        WEB0_PL_ABI_VERSION, sizeof(web0_pl_fn_desc_t), "move",
        point_move_arg_li,   2,                         WEB0_PL_TAG_U32,
        point_move,          point_move_name_li};
    if (host->add_method(host, point_desc.type_id, &move_desc) != WEB0_PL_OK) {
      return WEB0_PL_ERR_ARG;
    }
    // The same method twice is a refusal of the host too.
    if (host->add_method(host, point_desc.type_id, &move_desc) !=
        WEB0_PL_ERR_ARG) {
      return WEB0_PL_ERR_ARG;
    }
    // A method of a type this plugin never registered is no method.
    if (host->add_method(host, greet_arg_li, &move_desc) != WEB0_PL_ERR_ARG) {
      return WEB0_PL_ERR_ARG;
    }
  }
  return WEB0_PL_OK;
}

WEB0_PL_EXPORT int web0_plugin_main(const web0_pl_host_t* host,
                                    web0_pl_plugin_t* out) {
  if (!host || !out) {
    return WEB0_PL_ERR_ARG;
  }
  if (WEB0_PL_ABI_MAJOR(host->abi_version) != WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION) ||
      host->struct_size < WEB0_PL_FIELD_END(web0_pl_host_t, add_obj)) {
    return WEB0_PL_ERR_ABI;
  }
  /* The host allocated `out`: write the smaller of its size and this one. */
  uint32_t size = out->struct_size;
  if (size > sizeof(web0_pl_plugin_t)) {
    size = sizeof(web0_pl_plugin_t);
  }
  if (size < WEB0_PL_FIELD_END(web0_pl_plugin_t, register_fn)) {
    return WEB0_PL_ERR_ABI;
  }
  memset(out, 0, size);
  out->struct_size = size;
  out->abi_version = WEB0_PL_ABI_VERSION;
  out->plugin_name = "example";
  out->register_fn = register_all;
  return WEB0_PL_OK;
}
