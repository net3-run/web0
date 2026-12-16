// Prints what a C compiler makes of the header: the length of every struct and
// the offset of every field, one line per struct, then the values of the
// constants of the ABI, one per line, in the order of CONST_LI in
// tests/layout.rs.

#include <stddef.h>
#include <stdio.h>

#include "web0_plugin.h"

#define ROW_END(type, field) (unsigned)offsetof(type, field)

#define ROW(type, ...)                                     \
  do {                                                     \
    const size_t off_li[] = {__VA_ARGS__};                 \
    const size_t len = sizeof(off_li) / sizeof(off_li[0]); \
    printf("%s %zu [", #type, sizeof(type));               \
    for (size_t at = 0; at < len; ++at) {                  \
      if (at != 0) {                                       \
        printf(",");                                       \
      }                                                    \
      printf("%zu", off_li[at]);                           \
    }                                                      \
    printf("]\n");                                         \
  } while (0)

int main(void) {
  printf("WEB0_PL_ABI_VERSION=%u\n", (unsigned)WEB0_PL_ABI_VERSION);
  ROW(web0_pl_host_t,
      ROW_END(web0_pl_host_t, abi_version),
      ROW_END(web0_pl_host_t, struct_size),
      ROW_END(web0_pl_host_t, add_fn),
      ROW_END(web0_pl_host_t, add_obj),
      ROW_END(web0_pl_host_t, key_intern),
      ROW_END(web0_pl_host_t, obj_new),
      ROW_END(web0_pl_host_t, obj_get),
      ROW_END(web0_pl_host_t, obj_set),
      ROW_END(web0_pl_host_t, arr_new),
      ROW_END(web0_pl_host_t, arr_get),
      ROW_END(web0_pl_host_t, arr_set),
      ROW_END(web0_pl_host_t, arr_get_batch),
      ROW_END(web0_pl_host_t, arr_set_batch),
      ROW_END(web0_pl_host_t, throw_error),
      ROW_END(web0_pl_host_t, own_new),
      ROW_END(web0_pl_host_t, own_take),
      ROW_END(web0_pl_host_t, borrow),
      ROW_END(web0_pl_host_t, attach),
      ROW_END(web0_pl_host_t, attached),
      ROW_END(web0_pl_host_t, keep),
      ROW_END(web0_pl_host_t, kept),
      ROW_END(web0_pl_host_t, drop_keep),
      ROW_END(web0_pl_host_t, weak_ref),
      ROW_END(web0_pl_host_t, weak_get),
      ROW_END(web0_pl_host_t, drop_weak),
      ROW_END(web0_pl_host_t, create_fn),
      ROW_END(web0_pl_host_t, buf_alloc),
      ROW_END(web0_pl_host_t, buf_commit),
      ROW_END(web0_pl_host_t, buf_abort),
      ROW_END(web0_pl_host_t, buf_new),
      ROW_END(web0_pl_host_t, buf_pin),
      ROW_END(web0_pl_host_t, buf_unpin),
      ROW_END(web0_pl_host_t, buf_live),
      ROW_END(web0_pl_host_t, buf_live_release),
      ROW_END(web0_pl_host_t, buf_live_alive),
      ROW_END(web0_pl_host_t, spawn_blocking),
      ROW_END(web0_pl_host_t, caller_get),
      ROW_END(web0_pl_host_t, window_cap),
      ROW_END(web0_pl_host_t, window_op),
      ROW_END(web0_pl_host_t, ui_post),
      ROW_END(web0_pl_host_t, call_take),
      ROW_END(web0_pl_host_t, call_cancel),
      ROW_END(web0_pl_host_t, value_call),
      ROW_END(web0_pl_host_t, channel_new),
      ROW_END(web0_pl_host_t, channel_call),
      ROW_END(web0_pl_host_t, channel_emit),
      ROW_END(web0_pl_host_t, channel_drop),
      ROW_END(web0_pl_host_t, add_method),
      ROW_END(web0_pl_host_t, fast_env_of),
      ROW_END(web0_pl_host_t, keep_alive_add),
      ROW_END(web0_pl_host_t, keep_alive_release));
  ROW(web0_pl_window_op_t,
      ROW_END(web0_pl_window_op_t, abi_version),
      ROW_END(web0_pl_window_op_t, struct_size),
      ROW_END(web0_pl_window_op_t, kind),
      ROW_END(web0_pl_window_op_t, window_id),
      ROW_END(web0_pl_window_op_t, u));
  ROW(web0_pl_fn_desc_t,
      ROW_END(web0_pl_fn_desc_t, abi_version),
      ROW_END(web0_pl_fn_desc_t, struct_size),
      ROW_END(web0_pl_fn_desc_t, name),
      ROW_END(web0_pl_fn_desc_t, arg_tag_li),
      ROW_END(web0_pl_fn_desc_t, argc),
      ROW_END(web0_pl_fn_desc_t, ret_tag),
      ROW_END(web0_pl_fn_desc_t, entry),
      ROW_END(web0_pl_fn_desc_t, arg_name_li),
      ROW_END(web0_pl_fn_desc_t, fast_entry));
  ROW(web0_pl_result_t,
      ROW_END(web0_pl_result_t, abi_version),
      ROW_END(web0_pl_result_t, struct_size),
      ROW_END(web0_pl_result_t, status),
      ROW_END(web0_pl_result_t, code),
      ROW_END(web0_pl_result_t, window_id),
      ROW_END(web0_pl_result_t, generation),
      ROW_END(web0_pl_result_t, cap),
      ROW_END(web0_pl_result_t, subscription),
      ROW_END(web0_pl_result_t, state),
      ROW_END(web0_pl_result_t, message));
  printf("WEB0_PL_OK=%u\n", (unsigned)WEB0_PL_OK);
  printf("WEB0_PL_THROW=%u\n", (unsigned)WEB0_PL_THROW);
  printf("WEB0_PL_ERR_ABI=%u\n", (unsigned)WEB0_PL_ERR_ABI);
  printf("WEB0_PL_ERR_ARG=%u\n", (unsigned)WEB0_PL_ERR_ARG);
  printf("WEB0_PL_ERR_CLOSED=%u\n", (unsigned)WEB0_PL_ERR_CLOSED);
  printf("WEB0_PL_ERR_BORROW=%u\n", (unsigned)WEB0_PL_ERR_BORROW);
  printf("WEB0_PL_PENDING=%u\n", (unsigned)WEB0_PL_PENDING);
  printf("WEB0_PL_ERR_NOT_ALLOWED=%u\n", (unsigned)WEB0_PL_ERR_NOT_ALLOWED);
  printf("WEB0_PL_ERR_NO_WINDOW=%u\n", (unsigned)WEB0_PL_ERR_NO_WINDOW);
  printf("WEB0_PL_ERR_UNSUPPORTED=%u\n", (unsigned)WEB0_PL_ERR_UNSUPPORTED);
  printf("WEB0_PL_ERR_STATE=%u\n", (unsigned)WEB0_PL_ERR_STATE);
  printf("WEB0_PL_CALLER_HOST=%u\n", (unsigned)WEB0_PL_CALLER_HOST);
  printf("WEB0_PL_CALLER_PAGE=%u\n", (unsigned)WEB0_PL_CALLER_PAGE);
  printf("WEB0_PL_CALLER_WORKER=%u\n", (unsigned)WEB0_PL_CALLER_WORKER);
  printf("WEB0_PL_SHOW_NORMAL=%u\n", (unsigned)WEB0_PL_SHOW_NORMAL);
  printf("WEB0_PL_SHOW_MINIMIZED=%u\n", (unsigned)WEB0_PL_SHOW_MINIMIZED);
  printf("WEB0_PL_SHOW_MAXIMIZED=%u\n", (unsigned)WEB0_PL_SHOW_MAXIMIZED);
  printf("WEB0_PL_SHOW_FULLSCREEN=%u\n", (unsigned)WEB0_PL_SHOW_FULLSCREEN);
  printf("WEB0_PL_EVENT_MOVED=%u\n", (unsigned)WEB0_PL_EVENT_MOVED);
  printf("WEB0_PL_EVENT_RESIZED=%u\n", (unsigned)WEB0_PL_EVENT_RESIZED);
  printf("WEB0_PL_EVENT_FOCUSED=%u\n", (unsigned)WEB0_PL_EVENT_FOCUSED);
  printf("WEB0_PL_EVENT_BLURRED=%u\n", (unsigned)WEB0_PL_EVENT_BLURRED);
  printf("WEB0_PL_EVENT_CLOSED=%u\n", (unsigned)WEB0_PL_EVENT_CLOSED);
  printf("WEB0_PL_EVENT_SHOWN=%u\n", (unsigned)WEB0_PL_EVENT_SHOWN);
  printf("WEB0_PL_EVENT_HIDDEN=%u\n", (unsigned)WEB0_PL_EVENT_HIDDEN);
  printf("WEB0_PL_EVENT_READY=%u\n", (unsigned)WEB0_PL_EVENT_READY);
  printf("WEB0_PL_EVENT_CLOSE=%u\n", (unsigned)WEB0_PL_EVENT_CLOSE);
  printf("WEB0_PL_EVENT_TITLE=%u\n", (unsigned)WEB0_PL_EVENT_TITLE);
  printf("WEB0_PL_EVENT_UNRESPONSIVE=%u\n", (unsigned)WEB0_PL_EVENT_UNRESPONSIVE);
  printf("WEB0_PL_MODE_NORMAL=%u\n", (unsigned)WEB0_PL_MODE_NORMAL);
  printf("WEB0_PL_MODE_FRAMELESS=%u\n", (unsigned)WEB0_PL_MODE_FRAMELESS);
  printf("WEB0_PL_MODE_TRANSPARENT=%u\n", (unsigned)WEB0_PL_MODE_TRANSPARENT);
  printf("WEB0_PL_MODE_TOOL=%u\n", (unsigned)WEB0_PL_MODE_TOOL);
  printf("WEB0_PL_MODE_PET=%u\n", (unsigned)WEB0_PL_MODE_PET);
  printf("WEB0_PL_MODE_FULLSCREEN=%u\n", (unsigned)WEB0_PL_MODE_FULLSCREEN);
  printf("WEB0_PL_ERR_KIND_ERROR=%u\n", (unsigned)WEB0_PL_ERR_KIND_ERROR);
  printf("WEB0_PL_ERR_KIND_TYPE=%u\n", (unsigned)WEB0_PL_ERR_KIND_TYPE);
  printf("WEB0_PL_ERR_KIND_RANGE=%u\n", (unsigned)WEB0_PL_ERR_KIND_RANGE);
  printf("WEB0_PL_ERR_KIND_CUSTOM=%u\n", (unsigned)WEB0_PL_ERR_KIND_CUSTOM);
  printf("WEB0_PL_TAG_NONE=%u\n", (unsigned)WEB0_PL_TAG_NONE);
  printf("WEB0_PL_TAG_BOOL=%u\n", (unsigned)WEB0_PL_TAG_BOOL);
  printf("WEB0_PL_TAG_I32=%u\n", (unsigned)WEB0_PL_TAG_I32);
  printf("WEB0_PL_TAG_U32=%u\n", (unsigned)WEB0_PL_TAG_U32);
  printf("WEB0_PL_TAG_I64=%u\n", (unsigned)WEB0_PL_TAG_I64);
  printf("WEB0_PL_TAG_U64=%u\n", (unsigned)WEB0_PL_TAG_U64);
  printf("WEB0_PL_TAG_F64=%u\n", (unsigned)WEB0_PL_TAG_F64);
  printf("WEB0_PL_TAG_PTR=%u\n", (unsigned)WEB0_PL_TAG_PTR);
  printf("WEB0_PL_TAG_BUF=%u\n", (unsigned)WEB0_PL_TAG_BUF);
  printf("WEB0_PL_TAG_STR=%u\n", (unsigned)WEB0_PL_TAG_STR);
  printf("WEB0_PL_TAG_VALUE=%u\n", (unsigned)WEB0_PL_TAG_VALUE);
  printf("WEB0_PL_TAG_FUTURE=%u\n", (unsigned)WEB0_PL_TAG_FUTURE);
  printf("WEB0_PL_TAG_RES=%u\n", (unsigned)WEB0_PL_TAG_RES);
  printf("WEB0_PL_TAG_BUF_MUT=%u\n", (unsigned)WEB0_PL_TAG_BUF_MUT);
  printf("WEB0_PL_TAG_FN=%u\n", (unsigned)WEB0_PL_TAG_FN);
  printf("WEB0_PL_MAX_ARGS=%u\n", (unsigned)WEB0_PL_MAX_ARGS);
  return 0;
}
