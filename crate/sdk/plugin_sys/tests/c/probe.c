// Prints what a C compiler makes of the constants of the header: the ABI
// version, its halves, the length a struct needs to hold a field, and the
// values of the status and tag constants, one per line, in the order of
// CONST_LI in tests/layout.rs.

#include <stdio.h>

#include "web0_plugin.h"

int main(void) {
  printf("%u\n", WEB0_PL_ABI_VERSION);
  printf("%u\n", WEB0_PL_ABI_MAJOR(WEB0_PL_ABI_VERSION));
  printf("%u\n", WEB0_PL_ABI_MINOR(WEB0_PL_ABI_VERSION));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, add_obj));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_plugin_t, context_destroyed));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_fn_desc_t, entry));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_obj_desc_t, drop));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_fn_desc_t, arg_name_li));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, throw_error));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, create_fn));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, buf_unpin));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, buf_live_alive));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_future_t, drop));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_blocking_desc_t, drop));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, spawn_blocking));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_closure_desc_t, drop));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, caller_get));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, call_cancel));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, value_call));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, add_method));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, window_title_get));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, window_set));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_fn_desc_t, fast_entry));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_host_t, fast_env_of));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_channel_desc_t, drop));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_caller_t, origin));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_result_t, state));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_window_options_t, url));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_window_options_t, mode));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_window_options_t, title));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_window_options_t, parent));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_ui_task_t, run));
  printf("%u\n", (unsigned)WEB0_PL_FIELD_END(web0_pl_event_t, state));
  printf("%u\n", (unsigned)WEB0_PL_OK);
  printf("%u\n", (unsigned)WEB0_PL_THROW);
  printf("%u\n", (unsigned)WEB0_PL_ERR_ABI);
  printf("%u\n", (unsigned)WEB0_PL_ERR_ARG);
  printf("%u\n", (unsigned)WEB0_PL_ERR_CLOSED);
  printf("%u\n", (unsigned)WEB0_PL_ERR_BORROW);
  printf("%u\n", (unsigned)WEB0_PL_PENDING);
  printf("%u\n", (unsigned)WEB0_PL_ERR_NOT_ALLOWED);
  printf("%u\n", (unsigned)WEB0_PL_ERR_NO_WINDOW);
  printf("%u\n", (unsigned)WEB0_PL_ERR_UNSUPPORTED);
  printf("%u\n", (unsigned)WEB0_PL_ERR_STATE);
  printf("%u\n", (unsigned)WEB0_PL_CALLER_HOST);
  printf("%u\n", (unsigned)WEB0_PL_CALLER_PAGE);
  printf("%u\n", (unsigned)WEB0_PL_CALLER_WORKER);
  printf("%u\n", (unsigned)WEB0_PL_SHOW_NORMAL);
  printf("%u\n", (unsigned)WEB0_PL_SHOW_MINIMIZED);
  printf("%u\n", (unsigned)WEB0_PL_SHOW_MAXIMIZED);
  printf("%u\n", (unsigned)WEB0_PL_SHOW_FULLSCREEN);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_MOVED);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_RESIZED);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_FOCUSED);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_BLURRED);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_CLOSED);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_SHOWN);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_HIDDEN);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_READY);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_CLOSE);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_TITLE);
  printf("%u\n", (unsigned)WEB0_PL_EVENT_UNRESPONSIVE);
  printf("%u\n", (unsigned)WEB0_PL_MODE_NORMAL);
  printf("%u\n", (unsigned)WEB0_PL_MODE_FRAMELESS);
  printf("%u\n", (unsigned)WEB0_PL_MODE_TRANSPARENT);
  printf("%u\n", (unsigned)WEB0_PL_MODE_TOOL);
  printf("%u\n", (unsigned)WEB0_PL_MODE_PET);
  printf("%u\n", (unsigned)WEB0_PL_MODE_FULLSCREEN);
  printf("%u\n", (unsigned)WEB0_PL_ERR_KIND_ERROR);
  printf("%u\n", (unsigned)WEB0_PL_ERR_KIND_TYPE);
  printf("%u\n", (unsigned)WEB0_PL_ERR_KIND_RANGE);
  printf("%u\n", (unsigned)WEB0_PL_ERR_KIND_CUSTOM);
  printf("%u\n", (unsigned)WEB0_PL_TAG_NONE);
  printf("%u\n", (unsigned)WEB0_PL_TAG_BOOL);
  printf("%u\n", (unsigned)WEB0_PL_TAG_I32);
  printf("%u\n", (unsigned)WEB0_PL_TAG_U32);
  printf("%u\n", (unsigned)WEB0_PL_TAG_I64);
  printf("%u\n", (unsigned)WEB0_PL_TAG_U64);
  printf("%u\n", (unsigned)WEB0_PL_TAG_F64);
  printf("%u\n", (unsigned)WEB0_PL_TAG_PTR);
  printf("%u\n", (unsigned)WEB0_PL_TAG_BUF);
  printf("%u\n", (unsigned)WEB0_PL_TAG_STR);
  printf("%u\n", (unsigned)WEB0_PL_TAG_VALUE);
  printf("%u\n", (unsigned)WEB0_PL_TAG_FUTURE);
  printf("%u\n", (unsigned)WEB0_PL_TAG_RES);
  printf("%u\n", (unsigned)WEB0_PL_TAG_BUF_MUT);
  printf("%u\n", (unsigned)WEB0_PL_TAG_FN);
  printf("%u\n", (unsigned)WEB0_PL_MAX_ARGS);
  printf("%llu\n", (unsigned long long)WEB0_PL_MAX_EXTERNAL_BYTES);
  return 0;
}
