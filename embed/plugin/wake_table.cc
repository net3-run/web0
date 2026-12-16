#include "web0/plugin/wake_table.h"

#include "web0/plugin/async_task.h"
#include "web0/plugin/callback.h"

namespace web0 {

// The two wakes of the plugin layer that live beside the entries they name: the
// future of a plugin and the channel of a page. The wake of the builtin calls
// of a context lives with the context, and is instantiated there.
template class WakeTable<FutureEntryRef>;
template class WakeTable<ChannelEntryRef>;

}  // namespace web0
