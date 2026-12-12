// The host of the plugin modules on its own: a library loads, its name registers
// once, a second path of the same file is not loaded again, the futures of an
// async function coalesce their wakes and go with their context (0306), and the
// channels of the callbacks of the page run on the sequence of theirs (0308).
#include <algorithm>
#include <atomic>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "base/no_destructor.h"
#include "base/files/file_path.h"
#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/path_service.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/utf_string_conversions.h"
#include "base/synchronization/waitable_event.h"
#include "base/test/test_simple_task_runner.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "v8/include/v8-fast-api-calls.h"
#include "web0/client/lifecycle.h"
#include "web0/client/window_kind.h"
#include "web0/plugin/delivery.h"
#include "web0/include/web0_cap.h"
#include "web0/plugin/async_task.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/callback.h"
#include "web0/plugin/event_kind.h"
#include "web0/plugin/fast_call.h"
#include "web0/plugin/grant_table.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/window_shape.h"
#include "web0/plugin/web0_url.h"
#include "web0/platform/native_window.h"

namespace web0 {
namespace {

// The bits the table of `cap.h` names: the Rust vocabulary resolves them.
const uint32_t kCapWinRead = *CapOfName("win:read");
const uint32_t kCapWinWrite = *CapOfName("win:write");
const uint32_t kCapWinShape = *CapOfName("win:shape");
const uint32_t kCapWinCreate = *CapOfName("win:create");
const uint32_t kCapMsgHost = *CapOfName("msg:host");

// The drops of the futures of a test, as the plugin of one frees them.
int g_drops = 0;

void CountDrop(void* /* data */) {
  ++g_drops;
}

// A future of a test: the host of the test only reads its head and frees the
// pointed address, which no drop of the test touches.
web0_pl_future_t TestFuture() {
  web0_pl_future_t future = {};
  future.abi_version = WEB0_PL_ABI_VERSION;
  future.struct_size = sizeof(future);
  future.data = reinterpret_cast<void*>(1);
  future.drop = &CountDrop;
  return future;
}

TEST(PluginHost, LoadsAndDeduplicates) {
  base::FilePath exe_dir;
  ASSERT_TRUE(base::PathService::Get(base::DIR_EXE, &exe_dir));
  const std::string path = exe_dir.AppendASCII("web0_example.so").value();
  PluginHost::Get().Load({path, path}, base::FilePath());
  const Plugin* plugin = PluginHost::Get().Find("example");
  ASSERT_NE(plugin, nullptr);
  ASSERT_EQ(plugin->fn_li.size(), 5u);
  EXPECT_EQ(plugin->fn_li[0].name, "add");
  EXPECT_EQ(plugin->fn_li[1].name, "greet");
  EXPECT_EQ(plugin->fn_li[2].name, "fill");
  EXPECT_EQ(plugin->fn_li[3].name, "short");
  EXPECT_EQ(plugin->fn_li[4].name, "later");
  // A buffer to write is an argument the host takes (0305).
  const PluginFunction& fill = plugin->fn_li[2];
  EXPECT_EQ(fill.arg_tag_li,
            std::vector<web0_pl_tag_t>(
                {WEB0_PL_TAG_BUF_MUT, WEB0_PL_TAG_U32}));
  EXPECT_EQ(fill.arg_name_li, std::vector<std::string>({"bytes", "value"}));
  EXPECT_EQ(fill.ret_tag, WEB0_PL_TAG_U32);
  // The table of the last descriptor ends at its entry: its memory carries
  // names, but the ABI says they are not there, so the host reads none.
  EXPECT_TRUE(plugin->fn_li[3].arg_name_li.empty());

  // An async function is a descriptor like the others, and its value is a
  // future the host makes a Promise of (0306).
  const PluginFunction& later = plugin->fn_li[4];
  EXPECT_EQ(later.ret_tag, WEB0_PL_TAG_FUTURE);
  EXPECT_EQ(later.arg_tag_li,
            std::vector<web0_pl_tag_t>({WEB0_PL_TAG_U32}));
  EXPECT_EQ(later.arg_name_li, std::vector<std::string>({"n"}));

  // The names of the arguments came through with the tags (0303).
  const PluginFunction& add = plugin->fn_li[0];
  EXPECT_EQ(add.arg_tag_li, std::vector<web0_pl_tag_t>(
                                {WEB0_PL_TAG_I32, WEB0_PL_TAG_I32}));
  EXPECT_EQ(add.arg_name_li, std::vector<std::string>({"a", "b"}));
  EXPECT_EQ(add.ret_tag, WEB0_PL_TAG_I32);

  // The entry adds with no host call in between.
  web0_pl_slot_t arg_li[2] = {};
  arg_li[0].tag = WEB0_PL_TAG_I32;
  arg_li[0].u.i32 = 2;
  arg_li[1].tag = WEB0_PL_TAG_I32;
  arg_li[1].u.i32 = 40;
  web0_pl_slot_t ret = {};
  ASSERT_NE(add.entry, nullptr);
  EXPECT_EQ(add.entry(nullptr, arg_li, 2, &ret), WEB0_PL_OK);
  EXPECT_EQ(ret.tag, WEB0_PL_TAG_I32);
  EXPECT_EQ(ret.u.i32, 42);

  // The resource type came through with its name and its drop (0304), and the
  // table of the process finds it by the address the plugin named.
  ASSERT_EQ(plugin->obj_li.size(), 1u);
  const web0_pl_obj_desc_t& point = plugin->obj_li[0];
  EXPECT_EQ(std::string(point.type_name), "point");
  EXPECT_NE(point.drop, nullptr);
  EXPECT_EQ(PluginHost::Get().FindObj(point.type_id), &point);
  // A type no plugin registered is none.
  EXPECT_EQ(PluginHost::Get().FindObj(&point), nullptr);

  // The method of the type came through with the receiver of arg 0 (0308), and
  // a type without methods answers none.
  const std::vector<PluginFunction>* method_li =
      PluginHost::Get().FindMethods(point.type_id);
  ASSERT_NE(method_li, nullptr);
  ASSERT_EQ(method_li->size(), 1u);
  EXPECT_EQ((*method_li)[0].name, "move");
  EXPECT_EQ((*method_li)[0].arg_tag_li,
            std::vector<web0_pl_tag_t>(
                {WEB0_PL_TAG_RES, WEB0_PL_TAG_U32}));
  EXPECT_EQ((*method_li)[0].arg_name_li,
            std::vector<std::string>({"self", "dx"}));
  EXPECT_EQ((*method_li)[0].ret_tag, WEB0_PL_TAG_U32);
  // The entry of the method reads the receiver slot and the one after it.
  web0_pl_slot_t move_li[2] = {};
  move_li[0].tag = WEB0_PL_TAG_RES;
  move_li[1].tag = WEB0_PL_TAG_U32;
  move_li[1].u.u32 = 9;
  web0_pl_slot_t moved = {};
  EXPECT_EQ((*method_li)[0].entry(nullptr, move_li, 2, &moved), WEB0_PL_OK);
  EXPECT_EQ(moved.tag, WEB0_PL_TAG_U32);
  EXPECT_EQ(moved.u.u32, 9u);
  EXPECT_EQ(PluginHost::Get().FindMethods(&point), nullptr);
}

// The fast call of 0307: the binding of an entry whose tags the host takes,
// the refusal of a lie about the shape, and a signature the host keeps slow.
// The host of the test takes no real plugin through here: the template that
// binds one is the renderer's (0310).

// The entries of a test, whose addresses alone are read.
void FastEntryOfTest() {}
void FastEntryOfAnotherTest() {}

// The descriptor of a fast call of a test, of `tag_li` arguments, `ret`, and
// the entry `entry`.
web0_pl_fn_desc_t FastDescOf(const web0_pl_tag_t* tag_li,
                             uint32_t argc,
                             web0_pl_tag_t ret,
                             void* entry = reinterpret_cast<void*>(&FastEntryOfTest)) {
  web0_pl_fn_desc_t desc = {};
  desc.struct_size = WEB0_PL_FIELD_END(web0_pl_fn_desc_t, fast_entry);
  desc.arg_tag_li = tag_li;
  desc.argc = argc;
  desc.ret_tag = ret;
  desc.fast_entry = entry;
  return desc;
}

TEST(PluginFast, AnEntryWhoseTagsTheHostTakesGetsABindingOfItsOwn) {
  static const web0_pl_tag_t tag_li[] = {WEB0_PL_TAG_U32, WEB0_PL_TAG_U32};
  const web0_pl_fn_desc_t desc = FastDescOf(tag_li, 2, WEB0_PL_TAG_U32);
  PluginFunction fn;
  ASSERT_TRUE(FastOf(&desc, /*method=*/false, &fn));
  EXPECT_EQ(fn.fast_entry, reinterpret_cast<void*>(&FastEntryOfTest));
  const v8::CFunctionInfo* info = fn.c_fn.GetTypeInfo();
  ASSERT_NE(info, nullptr);
  EXPECT_EQ(fn.c_fn.GetAddress(), reinterpret_cast<void*>(&FastEntryOfTest));
  // The information of the call counts the receiver beside the arguments;
  // the options of the call ride outside the count.
  EXPECT_EQ(info->ArgumentCount(), 3u);
  EXPECT_TRUE(info->HasOptions());
  EXPECT_EQ(info->ArgumentInfo(0).GetType(), v8::CTypeInfo::Type::kV8Value);
  EXPECT_EQ(info->ReturnInfo().GetType(), v8::CTypeInfo::Type::kUint32);
  // An integer crosses as the double of the call site: the entry checks the
  // integrality and the range itself, and no flag of V8 cuts the value.
  EXPECT_EQ(info->ArgumentInfo(1).GetType(), v8::CTypeInfo::Type::kFloat64);
  EXPECT_EQ(info->ArgumentInfo(1).GetFlags(), v8::CTypeInfo::Flags::kNone);
  // A second function of the same signature shares the information of the
  // call, whose address holds for the process as V8 caches the one it names,
  // and keeps the entry of its own: two functions must not call one entry.
  const web0_pl_fn_desc_t other_desc =
      FastDescOf(tag_li, 2, WEB0_PL_TAG_U32,
                 reinterpret_cast<void*>(&FastEntryOfAnotherTest));
  PluginFunction other;
  ASSERT_TRUE(FastOf(&other_desc, /*method=*/false, &other));
  EXPECT_EQ(other.c_fn.GetTypeInfo(), info);
  EXPECT_EQ(other.c_fn.GetAddress(),
            reinterpret_cast<void*>(&FastEntryOfAnotherTest));
  EXPECT_EQ(fn.c_fn.GetAddress(), reinterpret_cast<void*>(&FastEntryOfTest));
}

TEST(PluginFast, ALieAboutTheShapeRefusesTheEntry) {
  PluginFunction fn;
  // The receiver and the options of the call are the least an entry carries.
  const web0_pl_fn_desc_t none_desc = FastDescOf(nullptr, 0, WEB0_PL_TAG_U32);
  EXPECT_FALSE(FastOf(&none_desc, /*method=*/false, &fn));
  // A method takes no fast entry on this host: the receiver of it goes
  // through the host of the call.
  static const web0_pl_tag_t res_li[] = {WEB0_PL_TAG_RES, WEB0_PL_TAG_U32};
  const web0_pl_fn_desc_t method_desc = FastDescOf(res_li, 2, WEB0_PL_TAG_U32);
  EXPECT_FALSE(FastOf(&method_desc, /*method=*/true, &fn));
  // The refusals left nothing behind.
  EXPECT_EQ(fn.fast_entry, nullptr);
  EXPECT_EQ(fn.c_fn.GetAddress(), nullptr);
}

// The entry of a test the descriptor names, whose address alone is read.
web0_pl_status_t ReadFunctionEntry(web0_pl_env_t /* env */,
                                   const web0_pl_slot_t* /* arg_li */,
                                   uint32_t /* argc */,
                                   web0_pl_slot_t* /* ret */) {
  return WEB0_PL_OK;
}

// The descriptor of a function of a test, as the registration reads it.
web0_pl_fn_desc_t FullDescOf(const web0_pl_tag_t* tag_li,
                             uint32_t argc,
                             web0_pl_tag_t ret,
                             void* fast_entry) {
  web0_pl_fn_desc_t desc = {};
  desc.abi_version = WEB0_PL_ABI_VERSION;
  desc.struct_size = WEB0_PL_FIELD_END(web0_pl_fn_desc_t, fast_entry);
  desc.name = "probe";
  desc.arg_tag_li = tag_li;
  desc.argc = argc;
  desc.ret_tag = ret;
  desc.entry = &ReadFunctionEntry;
  desc.fast_entry = fast_entry;
  return desc;
}

TEST(PluginFast, ReadFunctionRefusesALyingFastTail) {
  PluginFunction fn;
  // The receiver and the options of the call are the least an entry carries:
  // a fast entry without arguments lies about its shape.
  const web0_pl_fn_desc_t none_desc =
      FullDescOf(nullptr, 0, WEB0_PL_TAG_U32,
                 reinterpret_cast<void*>(&FastEntryOfTest));
  EXPECT_FALSE(ReadFunction(&none_desc, /*method=*/false, &fn));
  // A method takes no fast entry on this host.
  static const web0_pl_tag_t res_li[] = {WEB0_PL_TAG_RES, WEB0_PL_TAG_U32};
  const web0_pl_fn_desc_t method_desc =
      FullDescOf(res_li, 2, WEB0_PL_TAG_U32,
                 reinterpret_cast<void*>(&FastEntryOfTest));
  EXPECT_FALSE(ReadFunction(&method_desc, /*method=*/true, &fn));
  // More arguments than a call carries.
  static const web0_pl_tag_t many_li[WEB0_PL_MAX_ARGS + 1] = {};
  const web0_pl_fn_desc_t many_desc =
      FullDescOf(many_li, WEB0_PL_MAX_ARGS + 1, WEB0_PL_TAG_U32,
                 reinterpret_cast<void*>(&FastEntryOfTest));
  EXPECT_FALSE(ReadFunction(&many_desc, /*method=*/false, &fn));
  // A descriptor of the shape the host takes registers with its binding.
  static const web0_pl_tag_t ok_li[] = {WEB0_PL_TAG_U32, WEB0_PL_TAG_U32};
  const web0_pl_fn_desc_t ok_desc =
      FullDescOf(ok_li, 2, WEB0_PL_TAG_U32,
                 reinterpret_cast<void*>(&FastEntryOfTest));
  EXPECT_TRUE(ReadFunction(&ok_desc, /*method=*/false, &fn));
  EXPECT_EQ(fn.fast_entry, reinterpret_cast<void*>(&FastEntryOfTest));
  EXPECT_NE(fn.c_fn.GetAddress(), nullptr);
}

TEST(PluginFast, ASignatureTheHostKeepsSlowRegistersWithoutABinding) {
  // A value of JS, a bool, a string and a 64 bit integer cross a fast call
  // another way than the slow entry marshals them, and a string is no answer
  // of a fast call. The function registers with its slow entry alone: the SDK
  // and the host may disagree on what a fast call takes, and a page must not
  // lose a function over it.
  static const web0_pl_tag_t value_li[] = {WEB0_PL_TAG_VALUE};
  static const web0_pl_tag_t bool_li[] = {WEB0_PL_TAG_BOOL};
  static const web0_pl_tag_t wide_li[] = {WEB0_PL_TAG_I64};
  static const web0_pl_tag_t u32_li[] = {WEB0_PL_TAG_U32};
  const web0_pl_fn_desc_t slow_li[] = {
      FastDescOf(value_li, 1, WEB0_PL_TAG_U32),
      FastDescOf(bool_li, 1, WEB0_PL_TAG_U32),
      FastDescOf(wide_li, 1, WEB0_PL_TAG_U32),
      FastDescOf(u32_li, 1, WEB0_PL_TAG_STR)};
  for (const web0_pl_fn_desc_t& desc : slow_li) {
    PluginFunction fn;
    EXPECT_TRUE(FastOf(&desc, /*method=*/false, &fn));
    EXPECT_EQ(fn.fast_entry, nullptr);
    EXPECT_EQ(fn.c_fn.GetAddress(), nullptr);
  }
}

TEST(PluginFast, TheEnvOfAFastCallIsNoneWithoutAnIsolate) {
  EXPECT_EQ(FastEnvOf(nullptr), nullptr);
}

TEST(PluginFast, AOneByteStringGetsTheOneByteStringBinding) {
  static const web0_pl_tag_t tag_li[] = {WEB0_PL_TAG_STR};
  const web0_pl_fn_desc_t desc = FastDescOf(tag_li, 1, WEB0_PL_TAG_U32);
  PluginFunction fn;
  ASSERT_TRUE(FastOf(&desc, /*method=*/false, &fn));
  const v8::CFunctionInfo* info = fn.c_fn.GetTypeInfo();
  ASSERT_NE(info, nullptr);
  EXPECT_EQ(info->ArgumentInfo(1).GetType(),
            v8::CTypeInfo::Type::kSeqOneByteString);
}

// A table of one test context, with the runner that stands for its sequence and
// a poll that counts: the test decides when a task runs.
struct AsyncFixture {
  scoped_refptr<base::TestSimpleTaskRunner> runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  int polls = 0;
  AsyncTable table;

  AsyncFixture()
      : table(runner,
              base::BindRepeating(
                  [](int* polls, FutureEntry& /* entry */) { ++*polls; },
                  &polls)) {
    g_drops = 0;
  }
  ~AsyncFixture() { table.Close(); }

  uint64_t Add() { return table.Add(TestFuture()); }
};

TEST(PluginAsync, WakesOfOneFutureCoalesceIntoOnePoll) {
  AsyncFixture fixture;
  const uint64_t id = fixture.Add();
  ASSERT_NE(id, 0u);
  EXPECT_EQ(fixture.table.size(), 1u);
  for (int at = 0; at < 100; ++at) {
    AsyncTable::Wake(id);
  }
  // The hundred wakes posted one poll.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(fixture.polls, 1);
  // The poll left the future pending: the next wake posts the next poll.
  AsyncTable::Wake(id);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(fixture.polls, 2);
  fixture.table.Settle(id);
  EXPECT_EQ(fixture.table.size(), 0u);
  EXPECT_EQ(g_drops, 1);
  // A waker of a future that settled names nothing.
  AsyncTable::Wake(id);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 0u);
}

TEST(PluginAsync, CloseDropsEveryFutureOnceAndLateWakesDoNothing) {
  AsyncFixture fixture;
  uint64_t id_li[3] = {fixture.Add(), fixture.Add(), fixture.Add()};
  ASSERT_EQ(fixture.table.size(), 3u);
  fixture.table.Close();
  EXPECT_TRUE(fixture.table.is_closed());
  EXPECT_EQ(fixture.table.size(), 0u);
  EXPECT_EQ(g_drops, 3);
  // A second close drops nothing, and the host takes no new future.
  fixture.table.Close();
  EXPECT_EQ(g_drops, 3);
  EXPECT_EQ(fixture.Add(), 0u);
  // The wakers of the futures that went post nothing.
  for (const uint64_t id : id_li) {
    AsyncTable::Wake(id);
  }
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 0u);
  EXPECT_EQ(fixture.polls, 0);
}

TEST(PluginAsync, AQueuedPollOfAClosedFutureTouchesNothing) {
  AsyncFixture fixture;
  const uint64_t id = fixture.Add();
  AsyncTable::Wake(id);
  ASSERT_EQ(fixture.runner->NumPendingTasks(), 1u);
  // The context goes with the poll queued still: the task holds the entry, sees
  // the close, and never reaches the poll of the context.
  fixture.table.Close();
  EXPECT_EQ(g_drops, 1);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(fixture.polls, 0);
}

TEST(PluginAsync, AContextWithoutARunnerWaitsForNothing) {
  AsyncTable table(nullptr, base::RepeatingCallback<void(FutureEntry&)>());
  EXPECT_FALSE(table.has_runner());
  const uint64_t id = table.Add(TestFuture());
  ASSERT_NE(id, 0u);
  // A wake of it posts no task, and the close frees it.
  AsyncTable::Wake(id);
  table.Close();
}

// The work of a BlockingTask, and its drop, as the tests count them: the drop
// frees the probe, as the drop of a plugin frees its block.
struct BlockingProbe {
  int* runs;
  int* drops;
};

void CountBlockingRun(void* data) {
  ++*static_cast<BlockingProbe*>(data)->runs;
}

void CountBlockingDrop(void* data) {
  auto* probe = static_cast<BlockingProbe*>(data);
  ++*probe->drops;
  delete probe;
}

web0_pl_blocking_desc_t BlockingDescOf(BlockingProbe* probe) {
  web0_pl_blocking_desc_t desc = {};
  desc.abi_version = WEB0_PL_ABI_VERSION;
  desc.struct_size = sizeof(desc);
  desc.data = probe;
  desc.run = &CountBlockingRun;
  desc.drop = &CountBlockingDrop;
  return desc;
}

TEST(PluginAsync, ABlockingTaskDropsOnceWithoutItsWork) {
  int runs = 0;
  int drops = 0;
  {
    scoped_refptr<BlockingTask> task = base::MakeRefCounted<BlockingTask>(
        BlockingDescOf(new BlockingProbe{&runs, &drops}));
    // No reference is left and the pool never ran it: the destructor drops the
    // block once.
  }
  EXPECT_EQ(runs, 0);
  EXPECT_EQ(drops, 1);
}

TEST(PluginAsync, ABlockingTaskDropsOnceWithItsWork) {
  int runs = 0;
  int drops = 0;
  scoped_refptr<BlockingTask> task = base::MakeRefCounted<BlockingTask>(
      BlockingDescOf(new BlockingProbe{&runs, &drops}));
  task->Run();
  // The release of the task frees nothing more.
  task.reset();
  EXPECT_EQ(runs, 1);
  EXPECT_EQ(drops, 1);
}

TEST(PluginAsync, ABlockingTaskThePoolRefusedGoesBackToThePlugin) {
  int runs = 0;
  int drops = 0;
  auto* probe = new BlockingProbe{&runs, &drops};
  scoped_refptr<BlockingTask> task =
      base::MakeRefCounted<BlockingTask>(BlockingDescOf(probe));
  // The pool took no task, so the host drops nothing: the block goes back to
  // the plugin with the status, which frees it.
  task->Abandon();
  task.reset();
  // The test is the plugin here, and lets the probe go.
  delete probe;
  EXPECT_EQ(runs, 0);
  EXPECT_EQ(drops, 0);
}

// The descriptors of the channel calls of a test: the run counts itself, and
// the drop frees the probe once.
struct ChannelProbe {
  int* runs;
  int* drops;
};

web0_pl_status_t CountChannelRun(web0_pl_env_t /* env */,
                                 web0_pl_value_t /* fn */,
                                 void* data) {
  ++*static_cast<ChannelProbe*>(data)->runs;
  return WEB0_PL_OK;
}

void CountChannelDrop(void* data) {
  auto* probe = static_cast<ChannelProbe*>(data);
  ++*probe->drops;
  delete probe;
}

web0_pl_channel_desc_t ChannelDescOf(ChannelProbe* probe) {
  web0_pl_channel_desc_t desc = {};
  desc.abi_version = WEB0_PL_ABI_VERSION;
  desc.struct_size = sizeof(desc);
  desc.data = probe;
  desc.run = &CountChannelRun;
  desc.drop = &CountChannelDrop;
  return desc;
}

// The wakes of the channel calls of a test.
int g_channel_wakes = 0;

void CountChannelWake(uint64_t /* ctx */) {
  ++g_channel_wakes;
}

// The runner of a test channel, and the count of the calls that reached it.
struct ChannelFixture {
  std::shared_ptr<std::atomic<bool>> alive =
      std::make_shared<std::atomic<bool>>(true);
  scoped_refptr<base::TestSimpleTaskRunner> runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  int calls = 0;
  int runs = 0;
  int drops = 0;
  ChannelTable table{alive};

  ChannelFixture() {
    g_channel_wakes = 0;
    table.set_run(base::BindRepeating(
        [](int* calls, ChannelEntry& /* entry */, ChannelTask& task) {
          ++*calls;
          task.Run(nullptr, 0);
        },
        &calls));
    id = table.Add(v8::Global<v8::Function>(), runner);
  }
  ~ChannelFixture() { table.Close(nullptr); }

  // The descriptor of one call, and the probe behind it.
  web0_pl_channel_desc_t Start() {
    return ChannelDescOf(new ChannelProbe{&runs, &drops});
  }

  uint64_t id = 0;
};

TEST(PluginCallback, AChannelRunsOneCallOnItsRunnerAndDropsItOnce) {
  ChannelFixture fixture;
  ASSERT_NE(fixture.id, 0u);
  EXPECT_EQ(fixture.table.size(), 1u);
  const web0_pl_channel_desc_t desc = fixture.Start();
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  EXPECT_EQ(PostChannel(fixture.id, desc, waker), WEB0_PL_OK);
  // One call, one task on the sequence of the context.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(fixture.calls, 1);
  EXPECT_EQ(fixture.runs, 1);
  EXPECT_EQ(fixture.drops, 1);
  EXPECT_EQ(g_channel_wakes, 1);
  // A channel the process does not hold is closed, and the descriptor stays
  // with the plugin.
  web0_pl_channel_desc_t unknown = fixture.Start();
  EXPECT_EQ(PostChannel(fixture.id + 1, unknown, waker),
            WEB0_PL_ERR_CLOSED);
  unknown.drop(unknown.data);
  EXPECT_EQ(fixture.drops, 2);
  // The call of a channel that is there again.
  EXPECT_EQ(PostChannel(fixture.id, fixture.Start(), waker), WEB0_PL_OK);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(fixture.drops, 3);
  EXPECT_EQ(g_channel_wakes, 2);
}

TEST(PluginCallback, TheCloseOfAContextCancelsItsCallsOnce) {
  ChannelFixture fixture;
  ASSERT_NE(fixture.id, 0u);
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  EXPECT_EQ(PostChannel(fixture.id, fixture.Start(), waker), WEB0_PL_OK);
  EXPECT_EQ(PostChannel(fixture.id, fixture.Start(), waker), WEB0_PL_OK);
  // The close drops the descriptors of the calls that did not run, on this
  // thread, once each. The queued tasks meet a cancelled task and do nothing.
  fixture.table.Close(nullptr);
  EXPECT_EQ(fixture.drops, 2);
  EXPECT_EQ(fixture.runs, 0);
  EXPECT_EQ(fixture.calls, 0);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(fixture.drops, 2);
  EXPECT_EQ(g_channel_wakes, 0);
  // A channel of a closed context is closed.
  web0_pl_channel_desc_t desc = fixture.Start();
  EXPECT_EQ(PostChannel(fixture.id, desc, waker), WEB0_PL_ERR_CLOSED);
  desc.drop(desc.data);
}

TEST(PluginCallback, ADroppedChannelCancelsItsCallsAndAnswersClosed) {
  ChannelFixture fixture;
  ASSERT_NE(fixture.id, 0u);
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  EXPECT_EQ(PostChannel(fixture.id, fixture.Start(), waker), WEB0_PL_OK);
  EXPECT_TRUE(DropChannel(fixture.id));
  EXPECT_FALSE(DropChannel(fixture.id));
  // The retire and the call are two tasks of the sequence: the call meets a
  // cancelled channel, and the descriptor drops once.
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(fixture.runs, 0);
  EXPECT_EQ(fixture.calls, 0);
  EXPECT_EQ(fixture.drops, 1);
  EXPECT_EQ(g_channel_wakes, 0);
  web0_pl_channel_desc_t desc = fixture.Start();
  EXPECT_EQ(PostChannel(fixture.id, desc, waker), WEB0_PL_ERR_CLOSED);
  desc.drop(desc.data);
}

TEST(PluginCallback, AChannelOfAShutContextAnswersClosed) {
  ChannelFixture fixture;
  ASSERT_NE(fixture.id, 0u);
  // The flag of the context goes down before the close takes the channels: a
  // call from another thread touches nothing.
  fixture.alive->store(false);
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  web0_pl_channel_desc_t desc = fixture.Start();
  EXPECT_EQ(PostChannel(fixture.id, desc, waker), WEB0_PL_ERR_CLOSED);
  desc.drop(desc.data);
  fixture.table.Close(nullptr);
  desc = fixture.Start();
  EXPECT_EQ(PostChannel(fixture.id, desc, waker), WEB0_PL_ERR_CLOSED);
  desc.drop(desc.data);
}

TEST(PluginCallback, AChannelWithoutARunnerLeavesTheDescriptorWithThePlugin) {
  auto alive = std::make_shared<std::atomic<bool>>(true);
  ChannelTable table(alive);
  int calls = 0;
  table.set_run(base::BindRepeating([](int* calls, ChannelEntry& /* entry */,
                                       ChannelTask& task) {
    ++*calls;
    task.Run(nullptr, 0);
  }, &calls));
  const uint64_t id = table.Add(v8::Global<v8::Function>(), nullptr);
  ASSERT_NE(id, 0u);
  int runs = 0;
  int drops = 0;
  web0_pl_channel_desc_t desc = ChannelDescOf(new ChannelProbe{&runs, &drops});
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  // A context without a sequence waits for nothing: the plugin keeps the
  // descriptor, and the test frees it as the plugin would.
  g_channel_wakes = 0;
  EXPECT_EQ(PostChannel(id, desc, waker), WEB0_PL_ERR_STATE);
  EXPECT_EQ(drops, 0);
  if (desc.drop) {
    desc.drop(desc.data);
  }
  EXPECT_EQ(drops, 1);
  table.Close(nullptr);
  EXPECT_EQ(PostChannel(id, ChannelDescOf(nullptr), waker),
            WEB0_PL_ERR_CLOSED);
}

// A sequence that refuses every task, as one that shut down does.
class RefusingTaskRunner : public base::TestSimpleTaskRunner {
 public:
  RefusingTaskRunner() = default;

  bool PostDelayedTask(const base::Location& /* from_here */,
                       base::OnceClosure /* task */,
                       base::TimeDelta /* delay */) override {
    return false;
  }

 protected:
  ~RefusingTaskRunner() override = default;
};

// A sequence that refuses the next task once, then takes them: a post that
// failed once must leave no slot behind.
class OnceRefusingTaskRunner : public base::TestSimpleTaskRunner {
 public:
  OnceRefusingTaskRunner() = default;

  bool PostDelayedTask(const base::Location& from_here,
                       base::OnceClosure task,
                       base::TimeDelta delay) override {
    if (refuse) {
      refuse = false;
      return false;
    }
    return base::TestSimpleTaskRunner::PostDelayedTask(from_here,
                                                       std::move(task), delay);
  }

  bool refuse = false;

 protected:
  ~OnceRefusingTaskRunner() override = default;
};

// A sequence that runs its close under a post and then refuses it: the close
// takes the call between the queue of it and the post of it.
class ClosingTaskRunner : public base::TestSimpleTaskRunner {
 public:
  ClosingTaskRunner() = default;

  void set_before_post(base::OnceClosure before_post) {
    before_post_ = std::move(before_post);
  }

  bool PostDelayedTask(const base::Location& /* from_here */,
                       base::OnceClosure /* task */,
                       base::TimeDelta /* delay */) override {
    if (before_post_) {
      std::move(before_post_).Run();
    }
    return false;
  }

 protected:
  ~ClosingTaskRunner() override = default;

 private:
  base::OnceClosure before_post_;
};

TEST(PluginCallback, ARefusedPostLeavesTheDescriptorWithThePlugin) {
  auto alive = std::make_shared<std::atomic<bool>>(true);
  auto runner = base::MakeRefCounted<RefusingTaskRunner>();
  ChannelTable table(alive);
  int calls = 0;
  table.set_run(base::BindRepeating(
      [](int* calls, ChannelEntry& /* entry */, ChannelTask& task) {
        ++*calls;
        task.Run(nullptr, 0);
      },
      &calls));
  const uint64_t id = table.Add(v8::Global<v8::Function>(), runner);
  ASSERT_NE(id, 0u);
  int runs = 0;
  int drops = 0;
  web0_pl_channel_desc_t desc = ChannelDescOf(new ChannelProbe{&runs, &drops});
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  g_channel_wakes = 0;
  // The sequence took no task: the descriptor goes back to the plugin with the
  // status, so the host neither runs nor drops it.
  EXPECT_EQ(PostChannel(id, desc, waker), WEB0_PL_ERR_STATE);
  EXPECT_EQ(runs, 0);
  EXPECT_EQ(drops, 0);
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(g_channel_wakes, 0);
  // The plugin frees its allocation, once.
  desc.drop(desc.data);
  EXPECT_EQ(drops, 1);
  table.Close(nullptr);
}

TEST(PluginCallback, ACloseThatTakesTheCallDropsItOnceAndThePostAnswersOk) {
  auto alive = std::make_shared<std::atomic<bool>>(true);
  auto runner = base::MakeRefCounted<ClosingTaskRunner>();
  ChannelTable table(alive);
  int calls = 0;
  table.set_run(base::BindRepeating(
      [](int* calls, ChannelEntry& /* entry */, ChannelTask& task) {
        ++*calls;
        task.Run(nullptr, 0);
      },
      &calls));
  const uint64_t id = table.Add(v8::Global<v8::Function>(), runner);
  ASSERT_NE(id, 0u);
  // The close runs under the post and takes the call: the call is the host's,
  // and it drops the descriptor once. The post answers OK, as a call that ran
  // as far as the plugin can hear.
  runner->set_before_post(base::BindOnce(
      [](ChannelTable* table) { table->Close(nullptr); }, &table));
  int runs = 0;
  int drops = 0;
  web0_pl_channel_desc_t desc = ChannelDescOf(new ChannelProbe{&runs, &drops});
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  g_channel_wakes = 0;
  EXPECT_EQ(PostChannel(id, desc, waker), WEB0_PL_OK);
  EXPECT_EQ(runs, 0);
  EXPECT_EQ(drops, 1);
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(g_channel_wakes, 0);
  EXPECT_EQ(table.size(), 0u);
}

TEST(PluginCallback, AFrameReleasesTheSlotDataOfTheCall) {
  std::vector<std::unique_ptr<v8::String::Utf8Value>> text_li;
  std::vector<std::shared_ptr<v8::BackingStore>> buf_li;
  PluginHandle handle(nullptr);
  BufferTable buffer(nullptr);
  {
    RetainFrame frame(text_li, buf_li, handle, buffer);
    // The slots a call of a channel keeps: the text of a string and the store
    // of a buffer, both of the call alone.
    text_li.push_back(nullptr);
    buf_li.push_back(nullptr);
  }
  EXPECT_TRUE(text_li.empty());
  EXPECT_TRUE(buf_li.empty());
}


// The UI thread of a test: the tasks the service posts run when the test says
// so, and the window operations answer what the test wrote.
class FakeHostUi : public HostUi {
 public:
  FakeHostUi() : runner_(base::MakeRefCounted<base::TestSimpleTaskRunner>()) {}

  // The thread of a test is not the UI thread: every task is posted, and the
  // test runs it when it says so.
  bool OnUiThread() const override { return false; }

  bool PostToUi(base::OnceClosure task) override {
    if (refuse_post) {
      return false;
    }
    ++posted;
    runner_->PostTask(FROM_HERE, std::move(task));
    return true;
  }

  bool PostDelayedToUi(base::OnceClosure task, base::TimeDelta delay) override {
    if (refuse_post) {
      return false;
    }
    ++posted;
    // The delay lives with the test: a case that judges a callback and one
    // that judges the deadline of the same ask run apart (1303).
    delayed_li.push_back(std::move(task));
    return true;
  }

  // Runs the tasks whose delay the test holds, in the order they came.
  void RunDelayedTasks() {
    std::vector<base::OnceClosure> run_li = std::move(delayed_li);
    delayed_li.clear();
    for (base::OnceClosure& task : run_li) {
      std::move(task).Run();
    }
  }

  void RunWindowOp(const WindowOp& op, Done done) override {
    ++ops;
    last_op = op;
    HostResult result;
    result.window_id = op.window_id;
    result.generation = 3;
    result.cap = op.cap;
    result.state.bounds = HostRect{10, 20, 800, 600};
    result.state.show = WEB0_PL_SHOW_NORMAL;
    result.state.focused = 1;
    std::move(done).Run(result);
  }

  bool CheckWindow(const HostCaller& caller, int64_t window_id) override {
    last_caller = caller;
    last_window = window_id;
    return check;
  }

  HostSender SenderOf(const HostCaller& caller) override {
    last_sender_caller = caller;
    return HostSender{sender_id, sender_generation};
  }

  void SendMessage(int64_t window_id,
                   const std::string& channel,
                   const std::vector<uint8_t>& bytes) override {
    ++sent;
    sent_window = window_id;
    sent_channel = channel;
    sent_bytes = bytes;
  }

  scoped_refptr<base::TestSimpleTaskRunner> runner_;
  // The tasks with a delay, which RunPendingTasks does not take.
  std::vector<base::OnceClosure> delayed_li;
  bool refuse_post = false;
  bool check = true;
  int posted = 0;
  int ops = 0;
  int64_t last_window = 0;
  HostCaller last_caller;
  WindowOp last_op;
  // The message channel (1303): who the resolve answers for a sender, and
  // what the SendMessage of the startup script carried.
  int64_t sender_id = 5;
  uint32_t sender_generation = 7;
  HostCaller last_sender_caller;
  int sent = 0;
  int64_t sent_window = 0;
  std::string sent_channel;
  std::vector<uint8_t> sent_bytes;
};

// The wakes of the calls of a test, as the waker of a plugin counts them.
int g_call_wakes = 0;

void CountCallWake(uint64_t /* ctx */) {
  ++g_call_wakes;
}

// The data of a subscription of a test: the drops, counted.
int g_sub_drops = 0;
int g_ui_runs = 0;
int g_ui_drops = 0;

void CountSubDrop(void* /* data */) {
  ++g_sub_drops;
}

void CountEvent(web0_pl_env_t /* env */,
                void* /* data */,
                const web0_pl_event_t* /* event */) {}

web0_pl_status_t RunUiTask(void* /* data */) {
  ++g_ui_runs;
  return WEB0_PL_OK;
}

void DropUiTask(void* /* data */) {
  ++g_ui_drops;
}

// One call of a test, with the waker of a plugin and the struct of this ABI.
struct CallFixture {
  web0_pl_call_t call = {};

  CallFixture() {
    call.abi_version = WEB0_PL_ABI_VERSION;
    call.struct_size = sizeof(call);
    call.waker.ctx = 42;
    call.waker.wake = &CountCallWake;
    g_call_wakes = 0;
  }
};

web0_pl_ui_task_t UiTaskOf() {
  web0_pl_ui_task_t task = {};
  task.struct_size = sizeof(task);
  task.abi_version = WEB0_PL_ABI_VERSION;
  task.data = reinterpret_cast<void*>(7);
  task.run = &RunUiTask;
  task.drop = &DropUiTask;
  return task;
}

// What the events of a test carried last, as the deliver read it.
int g_delivered = 0;
int32_t g_last_kind = -1;

// The kind of the event the callback read last, as the drop of a subscription
// sees it: the drop runs after the closed event of the window.
int g_drop_kind = -1;

void CountSubDropAfterEvent(void* /* data */) {
  g_drop_kind = g_last_kind;
  ++g_sub_drops;
}
std::u16string& LastTitle() {
  static base::NoDestructor<std::u16string> title;
  return *title;
}
HostRect& LastBounds() {
  static HostRect bounds;
  return bounds;
}
uint64_t g_last_request = 0;
// The switch of a test whose callback of a close prevents it.
bool g_close_prevent = false;

// The close asks a test delivered, and the one the callback of the page
// prevented.
int g_close_callbacks = 0;
uint64_t g_close_request = 0;

// The deliver of a context whose callback of a close prevents it, as a page
// that keeps its window does (1303).
void DeliverClosePrevent(void* /* dispatch */,
                         const HostEventCallback& cb,
                         const HostEvent& event) {
  ++g_close_callbacks;
  g_close_request = event.request;
  if (event.request != 0) {
    HostService::Get().PreventClose(event.request);
  }
  if (!cb.call) {
    return;
  }
  web0_pl_event_t raw = {};
  raw.kind = event.kind;
  raw.window_id = event.window_id;
  raw.generation = event.generation;
  raw.state = web0_pl_window_state_t{
      web0_pl_rect_t{event.state.bounds.x, event.state.bounds.y,
                     event.state.bounds.width, event.state.bounds.height},
      event.state.show, event.state.on_top, event.state.focused};
  cb.call(nullptr, cb.data, &raw);
}

// The V8 side of the context of a test: it calls the callback of the
// subscription, as a real context does on its runner.
void DeliverToCallback(void* /* dispatch */,
                       const HostEventCallback& cb,
                       const HostEvent& event) {
  ++g_delivered;
  g_last_kind = event.kind;
  LastTitle() = base::UTF8ToUTF16(event.title);
  LastBounds() = event.state.bounds;
  g_last_request = event.request;
  if (g_close_prevent && event.request != 0) {
    HostService::Get().PreventClose(event.request);
  }
  if (!cb.call) {
    return;
  }
  web0_pl_event_t raw = {};
  raw.kind = event.kind;
  raw.window_id = event.window_id;
  raw.generation = event.generation;
  raw.state.bounds = web0_pl_rect_t{event.state.bounds.x, event.state.bounds.y,
                                    event.state.bounds.width,
                                    event.state.bounds.height};
  raw.state.show = event.state.show;
  raw.state.on_top = event.state.on_top;
  raw.state.focused = event.state.focused;
  cb.call(nullptr, cb.data, &raw);
}

// One event the deliver of the cap tests recorded: the data of its
// subscription, the kind, and the x of the bounds it carried.
struct DeliveredRecord {
  uint64_t subscription = 0;
  int32_t kind = -1;
  int32_t x = 0;
};

std::vector<DeliveredRecord>& DeliveredRecords() {
  static base::NoDestructor<std::vector<DeliveredRecord>> li;
  return *li;
}

void RecordDeliver(void* /* dispatch */,
                   const HostEventCallback& cb,
                   const HostEvent& event) {
  DeliveredRecords().push_back({reinterpret_cast<uintptr_t>(cb.data),
                                event.kind, event.state.bounds.x});
}

// The context of the cap tests: the deliver records every event with the data
// of its subscription, and the runner of the context holds the tasks.
struct CapFixture {
  FakeHostUi ui;
  scoped_refptr<base::TestSimpleTaskRunner> runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  uint64_t id = 0;

  CapFixture() {
    HostService::Get().SetUi(&ui);
    ContextRecord info;
    info.kind = CallerKind::kPage;
    info.origin = "https://test";
    info.sink.runner = runner;
    info.sink.deliver = &RecordDeliver;
    id = HostService::Get().RegisterContext(std::move(info));
    DeliveredRecords().clear();
    g_sub_drops = 0;
  }

  ~CapFixture() {
    HostService::Get().UnregisterContext(id);
    HostService::Get().SetUi(nullptr);
  }

  // One subscription whose data is `at`, as the record of a delivery names it.
  uint64_t SubscribeAt(uint32_t mask, uint64_t at) {
    HostEventCallback cb;
    cb.data = reinterpret_cast<void*>(at);
    cb.call = &CountEvent;
    cb.drop = &CountSubDrop;
    uint64_t subscription = 0;
    EXPECT_EQ(HostService::Get().Subscribe(id, 5, mask, cb, &subscription),
              WEB0_PL_OK);
    return subscription;
  }
};

// The context of a test, with the runner that stands for its sequence.
struct ContextFixture {
  FakeHostUi ui;
  scoped_refptr<base::TestSimpleTaskRunner> runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  uint64_t id = 0;

  ContextFixture() {
    g_call_wakes = 0;
    HostService::Get().SetUi(&ui);
    ContextRecord info;
    info.kind = CallerKind::kPage;
    info.origin = "https://test";
    info.token_hi = 1;
    info.token_lo = 2;
    info.sink.runner = runner;
    info.sink.deliver = &DeliverToCallback;
    id = HostService::Get().RegisterContext(std::move(info));
    HostService::Get().PublishCapabilities(0);
  }

  ~ContextFixture() {
    HostService::Get().UnregisterContext(id);
    HostService::Get().SetUi(nullptr);
  }

  HostResult Result(web0_pl_status_t* status = nullptr) {
    HostResult result;
    *status = HostService::Get().TakeCall(id, token, &result);
    return result;
  }
  void Start(WindowOpKind kind, uint64_t* out_token) {
    WindowOp op;
    op.kind = kind;
    op.window_id = 5;
    CallFixture call;
    EXPECT_EQ(HostService::Get().StartOp(id, std::move(op), &call.call,
                                         out_token),
              WEB0_PL_OK);
  }
  uint64_t token = 0;
};

// What the messages of the startup script of a test carried, as its
// deliverer read them (1303).
int g_msg_delivered = 0;
int64_t g_msg_window = 0;
uint32_t g_msg_generation = 0;
std::string& MsgChannel() {
  static base::NoDestructor<std::string> channel;
  return *channel;
}

std::vector<uint8_t>& MsgBytes() {
  static base::NoDestructor<std::vector<uint8_t>> bytes;
  return *bytes;
}

void DeliverHostMessageProbe(void* /* dispatch */, const HostMessage& message) {
  ++g_msg_delivered;
  g_msg_window = message.window_id;
  g_msg_generation = message.generation;
  MsgChannel() = message.channel;
  MsgBytes() = message.bytes;
}

// A page that sends, and the startup script that receives: two contexts of
// the service, with the runner of each.
struct MsgFixture {
  FakeHostUi ui;
  scoped_refptr<base::TestSimpleTaskRunner> page_runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  scoped_refptr<base::TestSimpleTaskRunner> host_runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  uint64_t page = 0;
  uint64_t host = 0;

  MsgFixture() {
    g_msg_delivered = 0;
    g_msg_window = 0;
    g_msg_generation = 0;
    MsgChannel().clear();
    MsgBytes().clear();
    HostService::Get().SetUi(&ui);
    ContextRecord page_info;
    page_info.kind = CallerKind::kPage;
    page_info.origin = "https://test";
    page_info.token_hi = 1;
    page_info.token_lo = 2;
    page_info.sink.runner = page_runner;
    page = HostService::Get().RegisterContext(std::move(page_info));
    ContextRecord host_info;
    host_info.kind = CallerKind::kHost;
    host_info.sink.runner = host_runner;
    host_info.msg_deliver = &DeliverHostMessageProbe;
    host = HostService::Get().RegisterContext(std::move(host_info));
    HostService::Get().PublishCapabilities(0);
  }

  ~MsgFixture() {
    HostService::Get().UnregisterContext(page);
    HostService::Get().UnregisterContext(host);
    HostService::Get().SetUi(nullptr);
  }
};

TEST(HostService, OneTaskPerCallAndTakeReleasesTheSlot) {
  ContextFixture fixture;
  ASSERT_NE(fixture.id, 0u);
  fixture.Start(WindowOpKind::kBoundsGet, &fixture.token);
  // One call, one task on the UI thread.
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 1u);
  // The result is not there before the UI thread ran the operation.
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(fixture.id, fixture.token, &result),
            WEB0_PL_PENDING);
  EXPECT_EQ(g_call_wakes, 0);
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(fixture.ui.ops, 1);
  EXPECT_EQ(g_call_wakes, 1);
  web0_pl_status_t status = WEB0_PL_OK;
  result = fixture.Result(&status);
  EXPECT_EQ(status, WEB0_PL_OK);
  EXPECT_EQ(result.window_id, 5);
  EXPECT_EQ(result.generation, 3u);
  EXPECT_EQ(result.state.bounds.width, 800);
  // The token named the slot once: a second take finds nothing.
  EXPECT_EQ(HostService::Get().TakeCall(fixture.id, fixture.token, &result),
            WEB0_PL_ERR_CLOSED);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
}

TEST(HostService, AZeroWakerFreesTheSlotOnCompletion) {
  ContextFixture fixture;
  WindowOp op;
  op.kind = WindowOpKind::kShow;
  op.window_id = 5;
  uint64_t token = 0;
  EXPECT_EQ(HostService::Get().StartOp(fixture.id, std::move(op), nullptr,
                                       &token),
            WEB0_PL_OK);
  ASSERT_NE(token, 0u);
  fixture.ui.runner_->RunPendingTasks();
  // Nothing waits for a fire-and-forget call: the host freed the slot.
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  EXPECT_EQ(g_call_wakes, 0);
}

TEST(HostService, TheCloseOfAContextCancelsEveryCall) {
  ContextFixture fixture;
  uint64_t first = 0;
  uint64_t second = 0;
  fixture.Start(WindowOpKind::kShow, &first);
  fixture.Start(WindowOpKind::kHide, &second);
  ASSERT_NE(first, second);
  EXPECT_EQ(HostService::Get().CallCount(), 2u);
  HostService::Get().UnregisterContext(fixture.id);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(fixture.id, first, &result),
            WEB0_PL_ERR_CLOSED);
  // The tasks of the UI thread are still there: they complete slots that are
  // gone, and touch nothing.
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  // The fixture unregisters a context that is gone already: a no-op.
}

TEST(HostService, ACancelLetsTheSlotGoAndTheLateResultIsDropped) {
  ContextFixture fixture;
  fixture.Start(WindowOpKind::kBoundsGet, &fixture.token);
  HostService::Get().CancelCall(fixture.id, fixture.token);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  fixture.ui.runner_->RunPendingTasks();
  // The operation ran, and its result went nowhere.
  EXPECT_EQ(fixture.ui.ops, 1);
  EXPECT_EQ(g_call_wakes, 0);
}

TEST(HostService, TheCapabilitiesAreASnapshotWithNoTask) {
  ContextFixture fixture;
  HostService::Get().PublishCapabilities(WEB0_PL_WINCAP_MOVE |
                                         WEB0_PL_WINCAP_SHOW_HIDE);
  EXPECT_EQ(HostService::Get().Capabilities(),
            WEB0_PL_WINCAP_MOVE | WEB0_PL_WINCAP_SHOW_HIDE);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, ASubscriptionDeliversEventsAndDropsOnce) {
  ContextFixture fixture;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  EXPECT_EQ(HostService::Get().Subscribe(fixture.id, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  ASSERT_NE(subscription, 0u);
  // The UI thread checks the identity before an event goes anywhere.
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 1u);
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(fixture.ui.last_window, 5);
  EXPECT_EQ(fixture.ui.last_caller.kind, CallerKind::kPage);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 1u);

  HostWindowState state;
  state.bounds = HostRect{0, 0, 100, 100};
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  // Two events of one kind while a task is in flight are one task.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  // Stopping the subscription drops its data once, on the runner of the
  // context, after the callbacks that may be running.
  HostService::Get().Unsubscribe(fixture.id, subscription);
  EXPECT_EQ(g_sub_drops, 0);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_sub_drops, 1);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_RESIZED, state);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 0u);
}

// The UI thread of a test that holds the post of the service until the test
// lets it go.
class BlockingHostUi : public FakeHostUi {
 public:
  bool PostToUi(base::OnceClosure task) override {
    entered_.Signal();
    release_.Wait();
    return FakeHostUi::PostToUi(std::move(task));
  }

  base::WaitableEvent entered_{base::WaitableEvent::ResetPolicy::AUTOMATIC,
                               base::WaitableEvent::InitialState::NOT_SIGNALED};
  base::WaitableEvent release_{base::WaitableEvent::ResetPolicy::AUTOMATIC,
                               base::WaitableEvent::InitialState::NOT_SIGNALED};
};

TEST(HostService, AShutdownWhileAPostIsUnderWayDropsOnceAndAnswersState) {
  BlockingHostUi ui;
  scoped_refptr<base::TestSimpleTaskRunner> runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  HostService::Get().SetUi(&ui);
  ContextRecord info;
  info.kind = CallerKind::kPage;
  info.origin = "https://test";
  info.sink.runner = runner;
  const uint64_t id = HostService::Get().RegisterContext(std::move(info));
  g_call_wakes = 0;
  g_ui_runs = 0;
  g_ui_drops = 0;
  CallFixture call;
  const web0_pl_ui_task_t task = UiTaskOf();
  uint64_t token = 0;
  // The shutdown starts after the post is under way: the entry of the call and
  // its post are one critical section, so the cancel comes after both.
  std::thread shutdown([&ui] {
    ui.entered_.Wait();
    ui.release_.Signal();
    HostService::Get().SetUi(nullptr);
  });
  EXPECT_EQ(HostService::Get().PostUiTask(id, task, &call.call, &token),
            WEB0_PL_OK);
  shutdown.join();
  // The task is cancelled for good; its data waits for the sequence of its
  // context, and the slot waits for the take with ERR_STATE.
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 0);
  EXPECT_EQ(runner->NumPendingTasks(), 1u);
  EXPECT_EQ(g_call_wakes, 1);
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(id, token, &result), WEB0_PL_OK);
  EXPECT_EQ(result.status, WEB0_PL_ERR_STATE);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  // The queued task sees the task cancelled: it runs nothing and drops
  // nothing. The data goes back on the sequence of the context, once.
  ui.runner_->RunPendingTasks();
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 0);
  runner->RunPendingTasks();
  EXPECT_EQ(g_ui_drops, 1);
  HostService::Get().UnregisterContext(id);
  HostService::Get().SetUi(nullptr);
}

// The UI side of a test that is the thread of the caller already: a task the
// service plans runs where it stands, and no post is made.
class InlineHostUi : public FakeHostUi {
 public:
  bool OnUiThread() const override { return true; }
  bool PostToUi(base::OnceClosure /* task */) override {
    ++refused;
    return false;
  }

  int refused = 0;
};

TEST(HostService, APlanOnTheUiThreadRunsOutsideTheLock) {
  InlineHostUi ui;
  HostService::Get().SetUi(&ui);
  auto runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  ContextRecord info;
  info.kind = CallerKind::kPage;
  info.origin = "https://test";
  info.sink.runner = runner;
  info.sink.deliver = &DeliverToCallback;
  const uint64_t id = HostService::Get().RegisterContext(std::move(info));
  g_call_wakes = 0;
  CallFixture call;
  WindowOp op;
  op.kind = WindowOpKind::kBoundsGet;
  op.window_id = 5;
  uint64_t token = 0;
  // The operation runs where the call stands, and its answer takes the lock
  // again: a plan run under the lock would deadlock here (1706).
  EXPECT_EQ(HostService::Get().StartOp(id, std::move(op), &call.call, &token),
            WEB0_PL_OK);
  EXPECT_EQ(ui.ops, 1);
  EXPECT_EQ(ui.refused, 0);
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(id, token, &result), WEB0_PL_OK);
  EXPECT_EQ(result.window_id, 5);
  HostService::Get().UnregisterContext(id);
  HostService::Get().SetUi(nullptr);
}

TEST(HostService, AShutdownSendsAQueuedUiTaskBackToItsContext) {
  ContextFixture fixture;
  g_ui_runs = 0;
  g_ui_drops = 0;
  CallFixture call;
  const web0_pl_ui_task_t task = UiTaskOf();
  uint64_t token = 0;
  ASSERT_EQ(HostService::Get().PostUiTask(fixture.id, task, &call.call, &token),
            WEB0_PL_OK);
  // The UI thread never ran the task; the shutdown sends the block back to
  // the sequence of its context, where the data of the plugin lives (1302).
  HostService::Get().SetUi(nullptr);
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 0);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 1);
  // The slot waits for the take, with the state of the shutdown.
  HostResult result;
  ASSERT_EQ(HostService::Get().TakeCall(fixture.id, token, &result),
            WEB0_PL_OK);
  EXPECT_EQ(result.status, WEB0_PL_ERR_STATE);
  EXPECT_EQ(g_call_wakes, 1);
}

TEST(HostService, ASubscriptionCheckAfterTheUiWentDropsOnce) {
  ContextFixture fixture;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.id, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  // The check of the subscription is queued on the UI thread; the UI goes
  // before it runs. The check re-reads the UI side and refuses, and the data
  // of the subscription goes once.
  HostService::Get().SetUi(nullptr);
  EXPECT_EQ(g_sub_drops, 0);
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_sub_drops, 1);
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 0u);
}

TEST(HostService, ACloseEventAfterTheUiWentPostsNothing) {
  ContextFixture fixture;
  g_close_prevent = false;
  g_delivered = 0;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.id, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  bool decided = false;
  bool allowed = true;
  HostWindowState state;
  HostService::Get().RequestClose(
      5, 3, state, base::BindOnce(
                        [](bool* decided, bool* allowed, bool ok) {
                          *decided = true;
                          *allowed = ok;
                        },
                        &decided, &allowed));
  // The delivery waits on the runner of the context; the UI goes before it
  // runs, and the shutdown decides the ask.
  ASSERT_EQ(fixture.runner->NumPendingTasks(), 1u);
  HostService::Get().SetUi(nullptr);
  EXPECT_TRUE(decided);
  EXPECT_FALSE(allowed);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
  fixture.runner->RunPendingTasks();
  // The delivery found no ask: no callback, and no report back to a UI that
  // is gone.
  EXPECT_EQ(g_delivered, 0);
  EXPECT_EQ(g_sub_drops, 1);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, AForeignContextCannotTakeACall) {
  ContextFixture fixture;
  fixture.Start(WindowOpKind::kShow, &fixture.token);
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(fixture.id + 1, fixture.token, &result),
            WEB0_PL_ERR_ARG);
  EXPECT_EQ(HostService::Get().CallCount(), 1u);
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().TakeCall(fixture.id, fixture.token, &result),
            WEB0_PL_OK);
}

TEST(HostService, AnOutOfRangeMaskIsRefused) {
  ContextFixture fixture;
  HostEventCallback cb;
  cb.call = &CountEvent;
  uint64_t subscription = 7;
  EXPECT_EQ(HostService::Get().Subscribe(fixture.id, 5, 0, cb, &subscription),
            WEB0_PL_ERR_ARG);
  EXPECT_EQ(HostService::Get().Subscribe(fixture.id, 5, WEB0_PL_EVENT_ALL + 1,
                                        cb, &subscription),
            WEB0_PL_ERR_ARG);
  EXPECT_EQ(subscription, 7u);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
}

TEST(HostService, NoEventFollowsTheCloseOfAWindow) {
  ContextFixture fixture;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.id, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostService::Get().WindowClosed(5, 1);
  // The closed event and the removal are two tasks of the runner.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 2u);
  // An event of the window that closed adds nothing: the subscription is
  // closing from the same critical section that queued those two.
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 2u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_sub_drops, 1);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
}

TEST(HostService, APageMessageFindsNoHostWithoutTheScript) {
  ContextFixture fixture;
  // One page, no startup script: the message goes nowhere (1303).
  EXPECT_FALSE(HostService::Get().PostHostMessage(
      fixture.id, "chan", std::vector<uint8_t>{1, 2, 3}));
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, APageMessageNamesItsWindowOnTheRunnerOfTheScript) {
  MsgFixture fx;
  // The message is taken, and waits for the resolve of the UI thread.
  EXPECT_TRUE(HostService::Get().PostHostMessage(
      fx.page, "chan", std::vector<uint8_t>{3, 1, 4}));
  EXPECT_EQ(HostService::Get().MessageCount(), 1u);
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 1u);
  EXPECT_EQ(g_msg_delivered, 0);
  fx.ui.runner_->RunPendingTasks();
  // The delivery is one task on the runner of the startup script, with the
  // window the resolve named (1303).
  EXPECT_EQ(fx.host_runner->NumPendingTasks(), 1u);
  EXPECT_EQ(g_msg_delivered, 0);
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 1);
  EXPECT_EQ(g_msg_window, 5);
  EXPECT_EQ(g_msg_generation, 7u);
  EXPECT_EQ(MsgChannel(), "chan");
  EXPECT_EQ(MsgBytes(), std::vector<uint8_t>({3, 1, 4}));
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
}

TEST(HostService, APageMessageOverTheCapIsRefused) {
  MsgFixture fx;
  std::vector<uint8_t> big(kHostMessageByteMax + 1, 1);
  EXPECT_FALSE(HostService::Get().PostHostMessage(fx.page, "chan", big));
  EXPECT_FALSE(HostService::Get().SendToPage(fx.host, 5, "chan", big));
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, APageMessageOfAFullChannelLosesTheNewest) {
  MsgFixture fx;
  for (size_t at = 0; at < kHostMessageInFlightMax; ++at) {
    ASSERT_TRUE(HostService::Get().PostHostMessage(
        fx.page, "chan", std::vector<uint8_t>{1}));
  }
  EXPECT_EQ(HostService::Get().MessageCount(), kHostMessageInFlightMax);
  // The channel is full: the newest ask goes, the older ones stay (1303).
  EXPECT_FALSE(HostService::Get().PostHostMessage(
      fx.page, "chan", std::vector<uint8_t>{2}));
  EXPECT_EQ(HostService::Get().MessageCount(), kHostMessageInFlightMax);
  fx.ui.runner_->RunPendingTasks();
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, static_cast<int>(kHostMessageInFlightMax));
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  // The channel drains: the next ask is taken again.
  EXPECT_TRUE(HostService::Get().PostHostMessage(
      fx.page, "chan", std::vector<uint8_t>{3}));
  EXPECT_EQ(HostService::Get().MessageCount(), 1u);
}

TEST(HostService, TheScriptSendsOneTaskToOneSendMessage) {
  MsgFixture fx;
  EXPECT_TRUE(HostService::Get().SendToPage(
      fx.host, 5, "chan", std::vector<uint8_t>{9, 8, 7}));
  // One ask, one task of the UI thread, and one SendMessage of it (1303).
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 1u);
  EXPECT_EQ(fx.ui.sent, 0);
  fx.ui.runner_->RunPendingTasks();
  EXPECT_EQ(fx.ui.sent, 1);
  EXPECT_EQ(fx.ui.sent_window, 5);
  EXPECT_EQ(fx.ui.sent_channel, "chan");
  EXPECT_EQ(fx.ui.sent_bytes, std::vector<uint8_t>({9, 8, 7}));
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, APageCannotSendToAPage) {
  MsgFixture fx;
  EXPECT_FALSE(HostService::Get().SendToPage(fx.page, 5, "chan", {}));
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, TheMessagesToThePagesHaveACapInFlight) {
  MsgFixture fx;
  for (size_t at = 0; at < kHostMessageInFlightMax; ++at) {
    ASSERT_TRUE(HostService::Get().SendToPage(fx.host, 5, "chan",
                                              std::vector<uint8_t>{1}));
  }
  // The UI thread holds the cap of the channel: a script in a loop is
  // refused here instead of piling a message per turn (1303).
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), kHostMessageInFlightMax);
  EXPECT_EQ(HostService::Get().SendCount(), kHostMessageInFlightMax);
  EXPECT_FALSE(HostService::Get().SendToPage(fx.host, 5, "chan",
                                             std::vector<uint8_t>{2}));
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), kHostMessageInFlightMax);
  // Every task that ran counts itself out: the next message is taken again.
  fx.ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().SendCount(), 0u);
  EXPECT_EQ(fx.ui.sent, static_cast<int>(kHostMessageInFlightMax));
  EXPECT_TRUE(HostService::Get().SendToPage(fx.host, 5, "chan",
                                            std::vector<uint8_t>{3}));
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 1u);
  fx.ui.runner_->RunPendingTasks();
  EXPECT_EQ(fx.ui.sent, static_cast<int>(kHostMessageInFlightMax) + 1);
}

TEST(HostService, TheCloseOfTheHostTakesItsMessagesWithIt) {
  MsgFixture fx;
  ASSERT_TRUE(HostService::Get().PostHostMessage(
      fx.page, "chan", std::vector<uint8_t>{1}));
  HostService::Get().UnregisterContext(fx.host);
  // The message that waited went with the receiver, and no ask is taken
  // from now on (1303).
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_FALSE(HostService::Get().PostHostMessage(
      fx.page, "chan", std::vector<uint8_t>{1}));
  EXPECT_FALSE(HostService::Get().SendToPage(fx.host, 5, "chan", {}));
  // The sends of the context that closed went with it, and the count of the
  // channel is back to zero.
  EXPECT_EQ(HostService::Get().SendCount(), 0u);
  fx.ui.runner_->RunPendingTasks();
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 0);
  EXPECT_EQ(fx.ui.sent, 0);
}

TEST(HostService, TheCloseOfTheSenderTakesItsMessagesWithIt) {
  MsgFixture fx;
  ASSERT_TRUE(HostService::Get().PostHostMessage(
      fx.page, "chan", std::vector<uint8_t>{1}));
  HostService::Get().UnregisterContext(fx.page);
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  fx.ui.runner_->RunPendingTasks();
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 0);
}

TEST(HostService, AShutdownLeavesNoMessageBehind) {
  MsgFixture fx;
  ASSERT_TRUE(HostService::Get().PostHostMessage(
      fx.page, "chan", std::vector<uint8_t>{1}));
  ASSERT_TRUE(HostService::Get().SendToPage(
      fx.host, 5, "chan", std::vector<uint8_t>{2}));
  HostService::Get().SetUi(nullptr);
  // The messages that waited are gone, and no ask is taken from now on
  // (1303).
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_FALSE(HostService::Get().SendToPage(fx.host, 5, "chan", {}));
  EXPECT_FALSE(HostService::Get().PostHostMessage(fx.page, "chan", {}));
  // The shutdown gives the slot of every send back: no count trails behind
  // the client (1706).
  EXPECT_EQ(HostService::Get().SendCount(), 0u);
  fx.ui.runner_->RunPendingTasks();
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 0);
  EXPECT_EQ(fx.ui.sent, 0);
}

TEST(HostService, AnEventTheSequenceRefusesLeavesNoSlotWaiting) {
  FakeHostUi ui;
  auto runner = base::MakeRefCounted<OnceRefusingTaskRunner>();
  HostService::Get().SetUi(&ui);
  ContextRecord info;
  info.kind = CallerKind::kPage;
  info.origin = "https://test";
  info.sink.runner = runner;
  info.sink.deliver = &DeliverToCallback;
  const uint64_t id = HostService::Get().RegisterContext(std::move(info));
  g_delivered = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                id, 5, 1u << WEB0_PL_EVENT_MOVED, cb, &subscription),
            WEB0_PL_OK);
  ui.runner_->RunPendingTasks();
  // The sequence of the context refuses the task of the event.
  runner->refuse = true;
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(runner->NumPendingTasks(), 0u);
  // The refused post left the slot free: the next event posts and lands.
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(runner->NumPendingTasks(), 1u);
  runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 1);
  HostService::Get().UnregisterContext(id);
  HostService::Get().SetUi(nullptr);
  runner->RunPendingTasks();
}

TEST(HostService, AMessageTheScriptRefusesLeavesNoEntry) {
  FakeHostUi ui;
  auto page_runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  auto host_runner = base::MakeRefCounted<OnceRefusingTaskRunner>();
  HostService::Get().SetUi(&ui);
  ContextRecord page_info;
  page_info.kind = CallerKind::kPage;
  page_info.origin = "https://test";
  page_info.sink.runner = page_runner;
  const uint64_t page = HostService::Get().RegisterContext(std::move(page_info));
  ContextRecord host_info;
  host_info.kind = CallerKind::kHost;
  host_info.sink.runner = host_runner;
  host_info.msg_deliver = &DeliverHostMessageProbe;
  const uint64_t host = HostService::Get().RegisterContext(std::move(host_info));
  g_msg_delivered = 0;
  MsgBytes().clear();
  ASSERT_TRUE(HostService::Get().PostHostMessage(page, "chan",
                                                 std::vector<uint8_t>{1}));
  // The resolve takes the message out of the table and posts the delivery;
  // the sequence of the script refuses that post.
  host_runner->refuse = true;
  ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_EQ(host_runner->NumPendingTasks(), 0u);
  EXPECT_EQ(g_msg_delivered, 0);
  // The next message goes all the way.
  ASSERT_TRUE(HostService::Get().PostHostMessage(page, "chan",
                                                 std::vector<uint8_t>{2}));
  ui.runner_->RunPendingTasks();
  EXPECT_EQ(host_runner->NumPendingTasks(), 1u);
  host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 1);
  EXPECT_EQ(MsgBytes(), std::vector<uint8_t>({2}));
  HostService::Get().UnregisterContext(page);
  HostService::Get().UnregisterContext(host);
  HostService::Get().SetUi(nullptr);
  host_runner->RunPendingTasks();
}

TEST(HostService, AShortUiTaskIsRefusedBeforeItsFields) {
  ContextFixture fixture;
  web0_pl_ui_task_t task = UiTaskOf();
  task.struct_size = WEB0_PL_FIELD_END(web0_pl_ui_task_t, drop) - 1;
  CallFixture call;
  uint64_t token = 0;
  EXPECT_EQ(HostService::Get().PostUiTask(fixture.id, task, &call.call, &token),
            WEB0_PL_ERR_ABI);
  EXPECT_EQ(token, 0u);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
  // A full struct with no run or no drop is malformed, and the block stays
  // with the plugin.
  g_ui_drops = 0;
  task.struct_size = sizeof(task);
  task.run = nullptr;
  EXPECT_EQ(HostService::Get().PostUiTask(fixture.id, task, &call.call, &token),
            WEB0_PL_ERR_ARG);
  EXPECT_EQ(g_ui_drops, 0);
}

uint64_t g_off_context = 0;
uint64_t g_off_subscription = 0;
bool g_in_callback = false;
bool g_dropped_in_callback = false;

void OffInCallback(web0_pl_env_t /* env */,
                   void* /* data */,
                   const web0_pl_event_t* /* event */) {
  g_in_callback = true;
  HostService::Get().Unsubscribe(g_off_context, g_off_subscription);
  g_in_callback = false;
}

void DropWatched(void* /* data */) {
  if (g_in_callback) {
    g_dropped_in_callback = true;
  }
  ++g_sub_drops;
}

TEST(HostService, AnOffInsideTheCallbackDropsAfterIt) {
  ContextFixture fixture;
  g_sub_drops = 0;
  g_in_callback = false;
  g_dropped_in_callback = false;
  HostEventCallback cb;
  cb.call = &OffInCallback;
  cb.drop = &DropWatched;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.id, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  g_off_context = fixture.id;
  g_off_subscription = subscription;
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  ASSERT_EQ(fixture.runner->NumPendingTasks(), 1u);
  // The callback stops its own subscription: the drop follows it on the
  // runner, never inside it.
  fixture.runner->RunPendingTasks();
  EXPECT_FALSE(g_dropped_in_callback);
  EXPECT_EQ(g_sub_drops, 0);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_sub_drops, 1);
  EXPECT_FALSE(g_dropped_in_callback);
}

TEST(HostService, TheShapeBitsAreChecked) {
  const uint32_t cap = WEB0_PL_WINCAP_FRAMELESS | WEB0_PL_WINCAP_TRANSPARENT |
                       WEB0_PL_WINCAP_LIVE_SHAPE;
  EXPECT_EQ(ShapeBitsStatus(cap, WEB0_PL_SHAPE_TRANSPARENT,
                            WEB0_PL_SHAPE_TRANSPARENT, /*runtime=*/true),
            WEB0_PL_OK);
  // A bit the ABI does not name is malformed.
  EXPECT_EQ(ShapeBitsStatus(cap, 1u << 30, 1u << 30, /*runtime=*/true),
            WEB0_PL_ERR_ARG);
  // A bit the platform cannot make is unsupported.
  EXPECT_EQ(ShapeBitsStatus(cap, WEB0_PL_SHAPE_ON_TOP, WEB0_PL_SHAPE_ON_TOP,
                            /*runtime=*/true),
            WEB0_PL_ERR_UNSUPPORTED);
  // The runtime needs the platform to change a shape at all.
  EXPECT_EQ(ShapeBitsStatus(WEB0_PL_WINCAP_FRAMELESS, WEB0_PL_SHAPE_FRAMELESS,
                            WEB0_PL_SHAPE_FRAMELESS, /*runtime=*/true),
            WEB0_PL_ERR_UNSUPPORTED);
  // The shape a window comes up with needs no live shape.
  EXPECT_EQ(ShapeBitsStatus(WEB0_PL_WINCAP_FRAMELESS, WEB0_PL_SHAPE_FRAMELESS,
                            WEB0_PL_SHAPE_FRAMELESS, /*runtime=*/false),
            WEB0_PL_OK);
  EXPECT_EQ(ShapeBitsStatus(0, 0, 0, /*runtime=*/true), WEB0_PL_OK);
}

TEST(HostService, ACoalescedWriteAnswersEveryWaiterOnce) {
  CoalescedWrite<int> write;
  int first = 0;
  int second = 0;
  const auto count = [](int* n, bool ok, const gfx::Rect& bounds) {
    if (ok && bounds.width() == 10) {
      ++*n;
    }
  };
  // The first write of the turn posts it; the next one replaces the value.
  EXPECT_TRUE(write.Add(1, base::BindOnce(count, &first)));
  EXPECT_FALSE(write.Add(2, base::BindOnce(count, &second)));
  EXPECT_EQ(write.value(), 2);
  std::vector<WriteDone> waiters = write.TakeWaiters();
  CoalescedWrite<int>::Answer(std::move(waiters), true,
                              gfx::Rect(0, 0, 10, 20));
  EXPECT_EQ(first, 1);
  EXPECT_EQ(second, 1);
  // A turn of its own starts again after the last one went.
  EXPECT_TRUE(write.Add(3, {}));
  // A write that did not land answers every waiter too, once.
  int failed = 0;
  const auto count_failed = [](int* n, bool ok, const gfx::Rect& /* bounds */) {
    if (!ok) {
      ++*n;
    }
  };
  EXPECT_FALSE(write.Add(4, base::BindOnce(count_failed, &failed)));
  CoalescedWrite<int>::Answer(write.TakeWaiters(), false, gfx::Rect());
  EXPECT_EQ(failed, 1);
}

TEST(HostService, AnAskTakesTheFirstVerdictOnce) {
  PendingAsk ask;
  ask.AddPending();
  // A subscriber that prevents the close is the verdict; the last callback
  // reports back, and the ask decides with it.
  EXPECT_TRUE(ask.Prevent());
  EXPECT_TRUE(ask.CallbackDone());
  bool allowed = true;
  AskDone done;
  EXPECT_TRUE(ask.Decide(&allowed, &done));
  EXPECT_FALSE(allowed);
  EXPECT_FALSE(done);
  // A second prevent and a second decision change nothing.
  EXPECT_FALSE(ask.Prevent());
  EXPECT_FALSE(ask.Decide(&allowed, &done));
  // The deadline that came first lets the close go on.
  PendingAsk timed_out;
  EXPECT_TRUE(timed_out.Timeout());
  EXPECT_TRUE(timed_out.Decide(&allowed, &done));
  EXPECT_TRUE(allowed);
}

TEST(HostService, AWriteQueueAppliesOneTurnAndCancelsOnClose) {
  WriteQueue<int> queue;
  int first = 0;
  int second = 0;
  int lost = 0;
  const auto count = [](int* n, bool ok, const gfx::Rect& bounds) {
    if (ok && bounds.width() == 10) {
      ++*n;
    }
  };
  const auto count_lost = [](int* n, bool ok, const gfx::Rect& /* bounds */) {
    if (!ok) {
      ++*n;
    }
  };
  // Two windows, one queue each: the first write of a turn posts the turn.
  EXPECT_TRUE(queue.Add(5, 1, base::BindOnce(count, &first)));
  EXPECT_TRUE(queue.Add(6, 2, base::BindOnce(count_lost, &lost)));
  EXPECT_FALSE(queue.Add(5, 3, base::BindOnce(count, &second)));
  // The turn applies the last value once, and every waiter hears where the
  // window landed.
  int applied = 0;
  queue.Flush(5, [&applied](int value, bool /* read_back */, gfx::Rect* landed) {
    applied = value;
    *landed = gfx::Rect(0, 0, 10, 20);
    return true;
  });
  EXPECT_EQ(applied, 3);
  EXPECT_EQ(first, 1);
  EXPECT_EQ(second, 1);
  // A window that is gone answers every waiter of its turn once.
  queue.Cancel(6);
  EXPECT_EQ(lost, 1);
  queue.Cancel(6);
  EXPECT_EQ(lost, 1);
}

TEST(HostService, ARefusedSubscriptionPostsNoEventAndDropsOnce) {
  ContextFixture fixture;
  fixture.ui.check = false;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.id, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  // The refusal answers the drop on the runner of the context, once.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_sub_drops, 1);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 0u);
}

TEST(HostService, TheCloseOfAWindowEmitsClosedThenDrops) {
  ContextFixture fixture;
  g_sub_drops = 0;
  g_delivered = 0;
  g_last_kind = -1;
  g_drop_kind = -1;
  HostEventCallback cb;
  cb.call = &CountEvent;
  cb.drop = &CountSubDropAfterEvent;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.id, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostService::Get().WindowClosed(5, 2);
  // The closed event and the removal are two tasks of the runner, in order.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 2u);
  fixture.runner->RunPendingTasks();
  // The callback heard the closed event once, and the drop ran after it, on
  // the kind of that event.
  EXPECT_EQ(g_delivered, 1);
  EXPECT_EQ(g_last_kind, WEB0_PL_EVENT_CLOSED);
  EXPECT_EQ(g_drop_kind, WEB0_PL_EVENT_CLOSED);
  EXPECT_EQ(g_sub_drops, 1);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
}

TEST(HostService, AUiTaskRunsAndDropsOnce) {
  ContextFixture fixture;
  g_ui_runs = 0;
  g_ui_drops = 0;
  CallFixture call;
  const web0_pl_ui_task_t task = UiTaskOf();
  uint64_t token = 0;
  EXPECT_EQ(HostService::Get().PostUiTask(fixture.id, task, &call.call, &token),
            WEB0_PL_OK);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 1u);
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(g_ui_runs, 1);
  EXPECT_EQ(g_ui_drops, 1);
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(fixture.id, token, &result),
            WEB0_PL_OK);
  EXPECT_EQ(g_call_wakes, 1);
}

TEST(HostService, AUiTaskThatNeverRanFreesOnThisThread) {
  ContextFixture fixture;
  g_ui_runs = 0;
  g_ui_drops = 0;
  CallFixture call;
  const web0_pl_ui_task_t task = UiTaskOf();
  uint64_t token = 0;
  ASSERT_EQ(HostService::Get().PostUiTask(fixture.id, task, &call.call, &token),
            WEB0_PL_OK);
  HostService::Get().CancelCall(fixture.id, token);
  // The cancel came before the UI thread ran the task: the block goes here.
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 1);
  // A task cancelled before it runs does nothing when its turn comes.
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 1);
}

TEST(HostService, AUiTaskTheHostRefusedStaysWithThePlugin) {
  ContextFixture fixture;
  fixture.ui.refuse_post = true;
  g_ui_drops = 0;
  CallFixture call;
  const web0_pl_ui_task_t task = UiTaskOf();
  uint64_t token = 0;
  EXPECT_EQ(HostService::Get().PostUiTask(fixture.id, task, &call.call, &token),
            WEB0_PL_ERR_STATE);
  // The task is the one of the plugin still: the host dropped nothing.
  EXPECT_EQ(g_ui_drops, 0);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
}

TEST(HostService, AShortStructIsRefusedAtTheBoundary) {
  ContextFixture fixture;
  web0_pl_call_t call = {};
  call.abi_version = WEB0_PL_ABI_VERSION;
  call.struct_size = WEB0_PL_FIELD_END(web0_pl_call_t, waker) - 1;
  EXPECT_FALSE(CallStructOkay(&call));
  call.struct_size = sizeof(call);
  EXPECT_TRUE(CallStructOkay(&call));
  EXPECT_TRUE(CallStructOkay(nullptr));

  web0_pl_caller_t caller = {};
  caller.abi_version = WEB0_PL_ABI_VERSION;
  caller.struct_size = WEB0_PL_FIELD_END(web0_pl_caller_t, origin) - 1;
  EXPECT_FALSE(CallerStructOkay(&caller));
  caller.struct_size = sizeof(caller);
  EXPECT_TRUE(CallerStructOkay(&caller));

  web0_pl_result_t result = {};
  result.abi_version = WEB0_PL_ABI_VERSION;
  result.struct_size = WEB0_PL_FIELD_END(web0_pl_result_t, status) - 1;
  EXPECT_FALSE(ResultStructOkay(&result));
  result.struct_size = sizeof(result);
  EXPECT_TRUE(ResultStructOkay(&result));
  result.abi_version += 0x1'0000;
  EXPECT_FALSE(ResultStructOkay(&result));

  // The call itself refuses the short descriptor before it reads the waker.
  WindowOp op;
  op.kind = WindowOpKind::kShow;
  uint64_t token = 0;
  call.abi_version = WEB0_PL_ABI_VERSION;
  call.struct_size = WEB0_PL_FIELD_END(web0_pl_call_t, waker) - 1;
  EXPECT_EQ(HostService::Get().StartOp(fixture.id, std::move(op), &call, &token),
            WEB0_PL_ERR_ABI);
  EXPECT_EQ(token, 0u);
}

// The modules of the client (1603): the table, the reserved names, the crop
// of a grant, and the source a page imports. None of it needs V8 or Blink.
namespace {

const BuiltinExport* ExportOf(const BuiltinModule& module,
                              std::string_view name) {
  for (const BuiltinExport& entry : module.export_li) {
    if (entry.name == name) {
      return &entry;
    }
  }
  return nullptr;
}

bool HasExport(const std::vector<const BuiltinExport*>& export_li,
               std::string_view name) {
  return std::any_of(export_li.begin(), export_li.end(),
                     [name](const BuiltinExport* entry) {
                       return entry->name == name;
                     });
}

TEST(PluginBuiltin, TheTableNamesTheModulesAndTheirExports) {
  const BuiltinModule* window = FindBuiltin("window");
  ASSERT_NE(window, nullptr);
  EXPECT_EQ(window->id, BuiltinModuleId::kWindow);
  const BuiltinModule* app = FindBuiltin("app");
  ASSERT_NE(app, nullptr);
  EXPECT_EQ(app->id, BuiltinModuleId::kApp);

  // `open` needs `win:create` and belongs to the three contexts; `self` is
  // the page alone, and needs `win:read`.
  const BuiltinExport* open = ExportOf(*window, "open");
  ASSERT_NE(open, nullptr);
  EXPECT_EQ(open->CapBit(), kCapWinCreate);
  EXPECT_EQ(open->caller, kCallerMain | kCallerPage | kCallerWorker);
  const BuiltinExport* self = ExportOf(*window, "self");
  ASSERT_NE(self, nullptr);
  EXPECT_EQ(self->CapBit(), kCapWinRead);
  EXPECT_EQ(self->caller, kCallerPage);
  const BuiltinExport* bounds = ExportOf(*window, "bounds");
  ASSERT_NE(bounds, nullptr);
  EXPECT_EQ(bounds->CapBit(), kCapWinRead);
  // The channel of the messages of the startup script (1303): a page or a
  // worker of `msg:host` sees `onMsg` and `postHost`; the startup script
  // sees the other half, `send` and `onHostMsg`, and never the pair of a
  // page.
  const BuiltinExport* on_msg = ExportOf(*window, "onMsg");
  ASSERT_NE(on_msg, nullptr);
  EXPECT_EQ(on_msg->CapBit(), kCapMsgHost);
  EXPECT_EQ(on_msg->caller, kCallerPage | kCallerWorker);
  const BuiltinExport* post_host = ExportOf(*window, "postHost");
  ASSERT_NE(post_host, nullptr);
  EXPECT_EQ(post_host->CapBit(), kCapMsgHost);
  EXPECT_EQ(post_host->caller, kCallerPage | kCallerWorker);
  const BuiltinExport* send = ExportOf(*window, "send");
  ASSERT_NE(send, nullptr);
  EXPECT_EQ(send->CapBit(), kCapMsgHost);
  EXPECT_EQ(send->caller, kCallerMain);
  const BuiltinExport* on_host_msg = ExportOf(*window, "onHostMsg");
  ASSERT_NE(on_host_msg, nullptr);
  EXPECT_EQ(on_host_msg->CapBit(), kCapMsgHost);
  EXPECT_EQ(on_host_msg->caller, kCallerMain);
  // The life cycle of 1604 lives in the module of the app, and `ready` of a
  // later round, is not an export of the window module: the startup script
  // talks over the module of the host (1303). `web0:app.load` is no export
  // either: 1001 brings it back with its binding (1603).
  for (const char* name : {"ready", "keepAlive", "exit", "load"}) {
    EXPECT_EQ(ExportOf(*window, name), nullptr) << name;
  }
  for (const char* name : {"ready", "send", "onHostMsg"}) {
    EXPECT_EQ(ExportOf(*app, name), nullptr) << name;
  }
  EXPECT_EQ(ExportOf(*app, "load"), nullptr);
  // The primitives of 1303 are here, with the capabilities they ask for.
  EXPECT_EQ(ExportOf(*window, "title")->CapBit(), kCapWinRead);
  EXPECT_EQ(ExportOf(*window, "set")->CapBit(), kCapWinWrite);
  EXPECT_EQ(ExportOf(*window, "focus")->CapBit(), kCapWinWrite);

  // The startup script keeps the calls of 1606; a page reads constants.
  EXPECT_EQ(ExportOf(*app, "loadPlugin")->caller, kCallerMain);
  EXPECT_EQ(ExportOf(*app, "allow")->caller, kCallerMain);
  EXPECT_EQ(ExportOf(*app, "name")->caller,
            kCallerMain | kCallerPage | kCallerWorker);
  EXPECT_EQ(ExportOf(*app, "arg_li")->CapBit(), 0u);

  EXPECT_TRUE(IsBuiltinName("window"));
  EXPECT_TRUE(IsBuiltinName("app"));
  EXPECT_FALSE(IsBuiltinName("myapp"));
  EXPECT_FALSE(IsBuiltinName("win"));
}

TEST(PluginBuiltin, AReservedNameIsNoPlugin) {
  EXPECT_TRUE(PluginHost::IsReservedName("window"));
  EXPECT_TRUE(PluginHost::IsReservedName("app"));
  EXPECT_FALSE(PluginHost::IsReservedName("example"));
  // The host refuses the name before it looks for a library of it: no plugin
  // answers `window` or `app` whatever the config names.
  EXPECT_EQ(PluginHost::Get().Find("window"), nullptr);
  EXPECT_EQ(PluginHost::Get().Find("app"), nullptr);
}

TEST(PluginBuiltin, AReservedNameInTheConfigIsSkipped) {
  // A name of a module of the client is refused before any path is resolved:
  // the config cannot take the name from the builtin.
  PluginHost::Get().Load({"window"}, base::FilePath());
  EXPECT_EQ(PluginHost::Get().Find("window"), nullptr);
}

TEST(PluginBuiltin, ALibraryNamedWindowIsSkipped) {
  base::FilePath exe_dir;
  ASSERT_TRUE(base::PathService::Get(base::DIR_EXE, &exe_dir));
  const std::string reserved = exe_dir.AppendASCII("web0_reserved.so").value();
  PluginHost::Get().Load({reserved}, base::FilePath());
  // The library names itself after a module of the client: the host logs and
  // skips it, and the builtin name answers no plugin.
  EXPECT_EQ(PluginHost::Get().Find("window"), nullptr);
  EXPECT_EQ(PluginHost::Get().Find("app"), nullptr);
  // The table took the plugins of the earlier Load, and a second Load of
  // another library appends to it: the latch that stopped a second Load is
  // gone, and the paths themselves are what dedups.
  const std::string example = exe_dir.AppendASCII("web0_example.so").value();
  PluginHost::Get().Load({example}, base::FilePath());
  EXPECT_NE(PluginHost::Get().Find("example"), nullptr);
}

TEST(PluginTable, TheCapabilityNamesAreTheVocabulary) {
  // The table of `cap.h` and the Rust vocabulary are one list of names and
  // bits: every name round trips, and the set of the table is the set of the
  // crate.
  const auto rust_bit = [](std::string_view name) {
    return web0_cap_of_name(web0_cap_text_t{name.data(), name.size()});
  };
  uint32_t all = 0;
  for (const CapEntry& cap : CapNameLi()) {
    EXPECT_EQ(rust_bit(cap.name), static_cast<int32_t>(cap.bit)) << cap.name;
    const web0_cap_text_t name = web0_cap_name(cap.bit);
    ASSERT_NE(name.at, nullptr) << cap.name;
    EXPECT_EQ(cap.name, std::string_view(name.at, name.len));
    EXPECT_EQ(CapOfName(cap.name), cap.bit) << cap.name;
    EXPECT_EQ(CapName(cap.bit), cap.name) << cap.name;
    EXPECT_EQ((all & cap.bit), 0u) << cap.name;
    all |= cap.bit;
  }
  EXPECT_EQ(all, AllCap());
  EXPECT_EQ(all, web0_cap_all());
  EXPECT_EQ(AppPageCap(), kCapWinRead | kCapWinWrite);
  EXPECT_FALSE(CapOfName("win:none").has_value());
  EXPECT_FALSE(CapOfName("").has_value());
  EXPECT_EQ(CapName(1u << 30), std::string_view());
  EXPECT_EQ(CapNameLi(kCapWinRead | kCapWinWrite), "win:read win:write");
  EXPECT_EQ(CapNameLi(kNoCap), "");
}

TEST(PluginTable, TheShapeNamesAreTheAbi) {
  // One table of the switches: names, bits and the capability of the platform
  // each one asks for.
  uint32_t all = 0;
  for (const ShapeKey& key : ShapeKeyLi()) {
    EXPECT_EQ(ShapeKeyOfName(key.name), &key) << key.name;
    EXPECT_EQ((key.bit & (key.bit - 1)), 0u) << key.name;
    EXPECT_EQ((all & key.bit), 0u) << key.name;
    all |= key.bit;
    EXPECT_TRUE(ShapeBitsKnown(key.bit, key.bit)) << key.name;
    EXPECT_EQ(ShapeBitsStatus(0xffffffffu, key.bit, key.bit, /*runtime=*/true),
              WEB0_PL_OK)
        << key.name;
  }
  EXPECT_EQ(all, kShapeAll);
  EXPECT_EQ(kShapeAll, WEB0_PL_SHAPE_FOCUSABLE | (WEB0_PL_SHAPE_FOCUSABLE - 1));
  EXPECT_FALSE(ShapeKeyOfName("nope"));
  EXPECT_FALSE(ShapeBitsKnown(1u << 30, 0));
  EXPECT_EQ(ShapeBitsStatus(0, 0, 0, /*runtime=*/true), WEB0_PL_OK);
  // A shape the platform cannot make is refused, and so is one that needs the
  // live shape of a window that is already there.
  EXPECT_EQ(ShapeBitsStatus(0, WEB0_PL_SHAPE_TRANSPARENT,
                            WEB0_PL_SHAPE_TRANSPARENT, /*runtime=*/false),
            WEB0_PL_ERR_UNSUPPORTED);
  EXPECT_EQ(ShapeBitsStatus(0, WEB0_PL_SHAPE_RESIZABLE,
                            WEB0_PL_SHAPE_RESIZABLE, /*runtime=*/true),
            WEB0_PL_ERR_UNSUPPORTED);
  EXPECT_EQ(ShapeBitsStatus(WEB0_PL_WINCAP_FRAMELESS | WEB0_PL_WINCAP_LIVE_SHAPE,
                            WEB0_PL_SHAPE_FRAMELESS,
                            WEB0_PL_SHAPE_FRAMELESS, /*runtime=*/true),
            WEB0_PL_OK);
  EXPECT_TRUE(ShapeDecorationContradicts(
      WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_DECORATED,
      WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_DECORATED));
  EXPECT_FALSE(ShapeDecorationContradicts(WEB0_PL_SHAPE_FRAMELESS,
                                          WEB0_PL_SHAPE_FRAMELESS));

  uint32_t shape = 0;
  uint32_t shape_have = 0;
  bool skip_taskbar = false;
  EXPECT_EQ(ExpandWindowMode(WEB0_PL_MODE_TOOL, &shape, &shape_have,
                             &skip_taskbar),
            WEB0_PL_OK);
  EXPECT_EQ(shape, WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_ON_TOP);
  EXPECT_EQ(shape_have, shape);
  EXPECT_TRUE(skip_taskbar);
  EXPECT_EQ(ExpandWindowMode(WEB0_PL_MODE_FULLSCREEN, &shape, &shape_have,
                             &skip_taskbar),
            WEB0_PL_OK);
  EXPECT_EQ(shape, WEB0_PL_SHAPE_FULLSCREEN);
  EXPECT_FALSE(skip_taskbar);
  EXPECT_EQ(ExpandWindowMode(99, &shape, &shape_have, &skip_taskbar),
            WEB0_PL_ERR_ARG);
  EXPECT_EQ(SkipTaskbarStatus(0, true), WEB0_PL_ERR_UNSUPPORTED);
  EXPECT_EQ(SkipTaskbarStatus(WEB0_PL_WINCAP_SKIP_TASKBAR, true), WEB0_PL_OK);
  EXPECT_EQ(SkipTaskbarStatus(0, false), WEB0_PL_OK);
}

TEST(PluginTable, TheEventNamesAreTheAbi) {
  // One table of the events: the names of the JavaScript side, the kinds of
  // the ABI and the merge channels of the service.
  ASSERT_EQ(std::size(kEventKindLi), static_cast<size_t>(kEventKindCount));
  uint32_t all = 0;
  int32_t at = 0;
  for (const EventKind& event : kEventKindLi) {
    EXPECT_EQ(event.kind, at++) << event.name;
    EXPECT_EQ(EventMaskOfName(event.name), 1u << event.kind) << event.name;
    EXPECT_EQ(EventNameOfKind(event.kind), event.name) << event.name;
    EXPECT_EQ(KindBit(event.kind), 1u << event.kind) << event.name;
    EXPECT_EQ(event.merge, event.channel >= 0) << event.name;
    EXPECT_EQ(ChannelOfKind(event.kind),
              event.merge ? event.channel : kEventChannelSequential)
        << event.name;
    EXPECT_EQ(EventKindOfName(event.name), event.kind) << event.name;
    all |= 1u << event.kind;
  }
  EXPECT_EQ(all, WEB0_PL_EVENT_ALL);
  EXPECT_EQ(EventMaskOfName("nope"), 0u);
  EXPECT_EQ(EventNameOfKind(99), std::string_view());
  EXPECT_EQ(KindBit(99), 0u);
  EXPECT_EQ(KindBit(-1), 0u);
  EXPECT_EQ(ChannelOfKind(99), kEventChannelSequential);
  EXPECT_FALSE(WindowEventKindOf(WEB0_PL_EVENT_CLOSE).has_value());
  EXPECT_FALSE(WindowEventKindOf(99).has_value());

  const WindowEventKind kind_li[] = {
      WindowEventKind::kMoved,      WindowEventKind::kResized,
      WindowEventKind::kFocused,    WindowEventKind::kBlurred,
      WindowEventKind::kShown,      WindowEventKind::kHidden,
      WindowEventKind::kReady,      WindowEventKind::kTitle,
      WindowEventKind::kUnresponsive,
  };
  for (WindowEventKind kind : kind_li) {
    const int32_t abi = AbiEventOf(kind);
    const std::optional<WindowEventKind> back = WindowEventKindOf(abi);
    ASSERT_TRUE(back.has_value()) << abi;
    EXPECT_EQ(*back, kind);
  }

  uint32_t app_all = 0;
  for (const AppEventEntry& event : AppEventNameLi()) {
    EXPECT_EQ(AppEventOfName(event.name), event.kind) << event.name;
    EXPECT_EQ(AppEventName(event.kind), event.name) << event.name;
    EXPECT_EQ((app_all & AppEventBit(event.kind)), 0u) << event.name;
    app_all |= AppEventBit(event.kind);
  }
  EXPECT_EQ(app_all, kAppEventAll);
  EXPECT_FALSE(AppEventOfName("quit").has_value());
  EXPECT_FALSE(AppEventOfName("").has_value());
}

TEST(PluginTable, TheWindowKindsAreTheAbi) {
  for (const WindowTrustEntry& entry : WindowTrustLi()) {
    EXPECT_EQ(TrustOfAbi(entry.abi), entry.trust) << entry.name;
    EXPECT_EQ(TrustOfName(entry.name), entry.trust) << entry.name;
    EXPECT_EQ(AbiOfTrust(entry.trust), entry.abi) << entry.name;
    EXPECT_STREQ(TrustName(entry.trust), entry.name);
  }
  EXPECT_FALSE(TrustOfAbi(99).has_value());
  EXPECT_FALSE(TrustOfName("nope").has_value());
  for (const NavPolicyEntry& entry : NavPolicyLi()) {
    EXPECT_EQ(NavOfAbi(entry.abi), entry.nav) << entry.name;
    EXPECT_EQ(NavOfName(entry.name), entry.nav) << entry.name;
    EXPECT_EQ(AbiOfNav(entry.nav), entry.abi) << entry.name;
    EXPECT_STREQ(NavName(entry.nav), entry.name);
  }
  EXPECT_FALSE(NavOfAbi(99).has_value());
  EXPECT_FALSE(NavOfName("nope").has_value());
  for (const NativeWindowStateEntry& entry : NativeWindowStateLi()) {
    EXPECT_EQ(StateOfAbi(entry.abi), entry.state);
    EXPECT_EQ(AbiOfState(entry.state), entry.abi);
  }
  EXPECT_FALSE(StateOfAbi(99).has_value());
}

TEST(PluginTable, ThePlatformCapabilityBitsAreTheAbi) {
  WindowCapabilities none;
  for (const PlatformCap& entry : PlatformCapLi()) {
    none.*entry.member = false;
  }
  EXPECT_EQ(PlatformCapBits(none), 0u);
  uint32_t all = 0;
  for (const PlatformCap& entry : PlatformCapLi()) {
    WindowCapabilities one = none;
    one.*entry.member = true;
    EXPECT_EQ(PlatformCapBits(one), entry.bit) << entry.name;
    EXPECT_EQ((all & entry.bit), 0u) << entry.name;
    all |= entry.bit;
  }
  EXPECT_EQ(all, (1u << 12) - 1);
}

TEST(PluginBuiltin, EveryExportHasABinding) {
  // A name of the table that no binding reaches is a module the page imports
  // and cannot call: `web0:app.load` was one before 1001.
  const auto has = [](std::initializer_list<std::string_view> name_li,
                      std::string_view name) {
    return std::find(name_li.begin(), name_li.end(), name) != name_li.end();
  };
  const BuiltinModule* window = FindBuiltin("window");
  ASSERT_NE(window, nullptr);
  for (const BuiltinExport& entry : window->export_li) {
    if (entry.CapBit() == 0) {
      EXPECT_TRUE(entry.name == "cap" ||
                  FindWindowConstant(entry.name) != nullptr)
          << entry.name;
    } else {
      EXPECT_TRUE(has({"open", "close", "show", "hide", "move", "drag",
                       "bounds", "boundsSet", "shapeSet", "on", "off", "self",
                       "title", "minimize", "maximize", "restore", "focus",
                       "set", "onMsg", "postHost", "send", "onHostMsg"},
                      entry.name))
          << entry.name;
    }
  }
  const BuiltinModule* app = FindBuiltin("app");
  ASSERT_NE(app, nullptr);
  for (const BuiltinExport& entry : app->export_li) {
    EXPECT_TRUE(has({"arg_li", "app_dir", "exe_dir", "name", "version",
                     "keepAlive", "exit", "on", "off", "loadPlugin", "allow"},
                    entry.name))
        << entry.name;
  }
}

TEST(PluginBuiltin, OneUrlRuleForBothLoaders) {
  // The four spellings of one module, and the ones that name no module.
  EXPECT_EQ(ModuleOfUrl("web0:app"), "app");
  EXPECT_EQ(ModuleOfUrl("web0:app/"), "app");
  EXPECT_EQ(ModuleOfUrl("web0://app"), "app");
  EXPECT_EQ(ModuleOfUrl("web0://app/"), "app");
  EXPECT_EQ(ModuleOfUrl("web0:myapp"), "myapp");
  EXPECT_EQ(ModuleOfUrl("web0:app/foo"), "");
  EXPECT_EQ(ModuleOfUrl("web0://app/foo"), "");
  EXPECT_EQ(ModuleOfUrl("web0:app//"), "");
  EXPECT_EQ(ModuleOfUrl("web0:"), "");
  EXPECT_EQ(ModuleOfUrl("https://app/"), "");
}

TEST(PluginBuiltin, TheUrlRuleRefusesANameThatIsNotUtf8) {
  EXPECT_EQ(ModuleOfUrl("web0:app\xff"), "");
  EXPECT_EQ(ModuleOfUrl("web0:app\xe4\xb8\xad"), "app\xe4\xb8\xad");
}

TEST(PluginHostChannel, TheScriptCarriesTheChannelAsJson) {
  // The quotes, the backslash and the control characters are the escapes of
  // JSON, and the bytes ride as base64.
  EXPECT_EQ(ScriptOfHostMessage("a\"b\\c\n", {1, 2}),
            "__web0Msg(\"a\\\"b\\\\c\\n\",\"AQI=\")");
}

TEST(PluginHostChannel, TheCapOfAMessageIsOneRule) {
  std::string error;
  EXPECT_TRUE(CheckHostMessage(std::string(kHostMessageByteMax, 'c'), 0,
                               &error));
  EXPECT_FALSE(CheckHostMessage(std::string(kHostMessageByteMax + 1, 'c'), 0,
                                &error));
  EXPECT_EQ(error,
            "a channel is at most " +
                base::NumberToString(kHostMessageByteMax) + " bytes");
  EXPECT_TRUE(CheckHostMessage("chan", kHostMessageByteMax, &error));
  EXPECT_FALSE(CheckHostMessage("chan", kHostMessageByteMax + 1, &error));
  EXPECT_EQ(error, "a message is at most " +
                       base::NumberToString(kHostMessageByteMax) + " bytes");
}

TEST(PluginHostChannel, TheBytesComeBackOutOfTheScript) {
  std::string channel;
  std::vector<uint8_t> bytes;
  ASSERT_TRUE(DecodeHostMessage("chan", "AQI=", &channel, &bytes));
  EXPECT_EQ(channel, "chan");
  EXPECT_EQ(bytes, std::vector<uint8_t>({1, 2}));
  // A call that named no value carries no body.
  ASSERT_TRUE(DecodeHostMessage("chan", "", &channel, &bytes));
  EXPECT_TRUE(bytes.empty());
  EXPECT_FALSE(DecodeHostMessage("chan", "!!", &channel, &bytes));
}

TEST(PluginBuiltin, TheGrantCropsTheExports) {
  const BuiltinModule* window = FindBuiltin("window");
  ASSERT_NE(window, nullptr);
  const BuiltinPlatform platform = BuiltinPlatformOfBuild();
  const uint32_t all = kCapWinRead | kCapWinWrite | kCapWinShape |
                       kCapWinCreate;
  // A page with the default set sees the read and write calls, and no
  // `open`, no shape call.
  const std::vector<const BuiltinExport*> read_write = CropBuiltin(
      *window, kCallerPage, kCapWinRead | kCapWinWrite, platform);
  EXPECT_TRUE(HasExport(read_write, "self"));
  EXPECT_TRUE(HasExport(read_write, "bounds"));
  EXPECT_TRUE(HasExport(read_write, "boundsSet"));
  EXPECT_TRUE(HasExport(read_write, "close"));
  EXPECT_FALSE(HasExport(read_write, "open"));
  EXPECT_FALSE(HasExport(read_write, "shapeSet"));
  // The channel of the messages is `msg:host`, and no bit of the window set
  // brings it (1303).
  EXPECT_FALSE(HasExport(read_write, "onMsg"));
  EXPECT_FALSE(HasExport(read_write, "postHost"));
  // Every grant of the table sees every page export.
  const std::vector<const BuiltinExport*> every =
      CropBuiltin(*window, kCallerPage, all, platform);
  EXPECT_TRUE(HasExport(every, "open"));
  EXPECT_TRUE(HasExport(every, "shapeSet"));
  EXPECT_FALSE(HasExport(every, "onMsg"));
  const std::vector<const BuiltinExport*> with_msg =
      CropBuiltin(*window, kCallerPage, all | kCapMsgHost, platform);
  EXPECT_TRUE(HasExport(with_msg, "onMsg"));
  EXPECT_TRUE(HasExport(with_msg, "postHost"));
  // A page export that is not the page's is not in a worker set.
  const std::vector<const BuiltinExport*> worker =
      CropBuiltin(*window, kCallerWorker, all, platform);
  EXPECT_FALSE(HasExport(worker, "self"));
  EXPECT_TRUE(HasExport(worker, "bounds"));
  // A worker holds the channel too (1303).
  const std::vector<const BuiltinExport*> worker_msg =
      CropBuiltin(*window, kCallerWorker, kCapMsgHost, platform);
  EXPECT_TRUE(HasExport(worker_msg, "onMsg"));
  EXPECT_TRUE(HasExport(worker_msg, "postHost"));
  // The other half of the channel is the startup script's alone (1303).
  const std::vector<const BuiltinExport*> main_msg =
      CropBuiltin(*window, kCallerMain, all | kCapMsgHost, platform);
  EXPECT_TRUE(HasExport(main_msg, "send"));
  EXPECT_TRUE(HasExport(main_msg, "onHostMsg"));
  EXPECT_FALSE(HasExport(main_msg, "onMsg"));
  EXPECT_FALSE(HasExport(main_msg, "postHost"));
  const std::vector<const BuiltinExport*> page_msg =
      CropBuiltin(*window, kCallerPage, all | kCapMsgHost, platform);
  EXPECT_FALSE(HasExport(page_msg, "send"));
  EXPECT_FALSE(HasExport(page_msg, "onHostMsg"));
  // No grant, no call: what is left needs no capability, the numbers of the
  // module and the table of the platform, which are data and not a way to a
  // window.
  const std::vector<const BuiltinExport*> none =
      CropBuiltin(*window, kCallerPage, 0, platform);
  EXPECT_FALSE(HasExport(none, "self"));
  EXPECT_FALSE(HasExport(none, "bounds"));
  EXPECT_TRUE(HasExport(none, "cap"));
  EXPECT_TRUE(HasExport(none, "MODE_PET"));
  for (const BuiltinExport* entry : none) {
    EXPECT_EQ(entry->CapBit(), 0u);
  }
  const BuiltinModule* app = FindBuiltin("app");
  ASSERT_NE(app, nullptr);
  const std::vector<const BuiltinExport*> constants =
      CropBuiltin(*app, kCallerPage, 0, platform);
  EXPECT_TRUE(HasExport(constants, "arg_li"));
  EXPECT_TRUE(HasExport(constants, "app_dir"));
  EXPECT_FALSE(HasExport(constants, "loadPlugin"));
  EXPECT_FALSE(HasExport(constants, "allow"));
  // The same mask crops a direct `__web0Bind`: a smaller grant sees less than
  // the source that was made for the larger one.
  const std::vector<const BuiltinExport*> direct =
      CropBuiltin(*window, kCallerPage, kCapWinRead, platform);
  EXPECT_TRUE(HasExport(direct, "bounds"));
  EXPECT_FALSE(HasExport(direct, "close"));
}

TEST(PluginBuiltin, TheHostBindsTheCallsOfTheMainScript) {
  // The startup script and a page import one table: the host sees every name
  // of the page except the ones that speak for the page itself, and the other
  // half of the host channel (1303, 1703).
  const BuiltinModule* window = FindBuiltin("window");
  ASSERT_NE(window, nullptr);
  const BuiltinPlatform platform = BuiltinPlatformOfBuild();
  const uint32_t grant = AllCap();
  const std::vector<const BuiltinExport*> host =
      CropBuiltin(*window, kCallerMain, grant, platform);
  const std::vector<const BuiltinExport*> page =
      CropBuiltin(*window, kCallerPage, grant, platform);
  for (const BuiltinExport* entry : page) {
    if (entry->name == "self" || entry->name == "onMsg" ||
        entry->name == "postHost") {
      EXPECT_FALSE(HasExport(host, entry->name)) << entry->name;
      continue;
    }
    EXPECT_TRUE(HasExport(host, entry->name)) << entry->name;
  }
  for (const BuiltinExport* entry : host) {
    EXPECT_TRUE(IsExportIdentifier(entry->name)) << entry->name;
    if (!HasExport(page, entry->name)) {
      EXPECT_TRUE(entry->name == "send" || entry->name == "onHostMsg")
          << entry->name;
    }
  }
}

TEST(PluginBuiltin, IsExportIdentifierRejectsWhatAModuleMayNotName) {
  EXPECT_TRUE(IsExportIdentifier("add"));
  EXPECT_TRUE(IsExportIdentifier("$x_1"));
  EXPECT_FALSE(IsExportIdentifier(""));
  EXPECT_FALSE(IsExportIdentifier("1x"));
  EXPECT_FALSE(IsExportIdentifier("a-b"));
  EXPECT_FALSE(IsExportIdentifier("import"));
  EXPECT_FALSE(IsExportIdentifier("__web0_m"));
}

TEST(PluginBuiltin, TheSourceNamesOnlyTheCroppedExports) {
  const BuiltinModule* window = FindBuiltin("window");
  ASSERT_NE(window, nullptr);
  const BuiltinPlatform platform = BuiltinPlatformOfBuild();
  const std::string source = BuiltinSource(
      *window, kCallerPage, kCapWinRead | kCapWinWrite, platform);
  EXPECT_NE(source.find("const __web0_m = __web0Bind(\"window\");"),
            std::string::npos);
  EXPECT_NE(source.find("export const self = __web0_m.self;"),
            std::string::npos);
  EXPECT_NE(source.find("export const bounds = __web0_m.bounds;"),
            std::string::npos);
  EXPECT_EQ(source.find("open"), std::string::npos);
  // `title` reads with `win:read` (1303), so the read and write set has it.
  EXPECT_NE(source.find("export const title = __web0_m.title;"),
            std::string::npos);
  // The channel of the messages rides with `msg:host` (1303).
  EXPECT_EQ(source.find("onMsg"), std::string::npos);
  EXPECT_EQ(source.find("postHost"), std::string::npos);
  EXPECT_NE(source.find("export {};\n"), std::string::npos);
  // The source of a page is written for the largest grant, and the object is
  // cropped again at bind: a name out of the grant is exported and reads
  // `undefined`, never a module that failed to load.
  const uint32_t every_cap =
      kCapWinRead | kCapWinWrite | kCapWinShape | kCapWinCreate;
  const std::string full =
      BuiltinSource(*window, kCallerPage, every_cap, platform);
  EXPECT_NE(full.find("export const open = __web0_m.open;"),
            std::string::npos);
  // `msg:host` with the window set: the page reads the channel too (1303).
  const std::string with_msg = BuiltinSource(
      *window, kCallerPage, every_cap | kCapMsgHost, platform);
  EXPECT_NE(with_msg.find("export const onMsg = __web0_m.onMsg;"),
            std::string::npos);
  EXPECT_NE(with_msg.find("export const postHost = __web0_m.postHost;"),
            std::string::npos);
  // The startup script never sees the channel of a page: it talks over the
  // other half of the module (1303).
  const std::string main_source =
      BuiltinSource(*window, kCallerMain, every_cap | kCapMsgHost, platform);
  EXPECT_EQ(main_source.find("onMsg"), std::string::npos);
  EXPECT_EQ(main_source.find("postHost"), std::string::npos);
  EXPECT_NE(main_source.find("export const send = __web0_m.send;"),
            std::string::npos);
  EXPECT_NE(main_source.find("export const onHostMsg = __web0_m.onHostMsg;"),
            std::string::npos);
  const std::vector<const BuiltinExport*> read_only =
      CropBuiltin(*window, kCallerPage, kCapWinRead, platform);
  EXPECT_FALSE(HasExport(read_only, "open"));
  // No grant: the bind is there, and the exports are the ones that need no
  // capability.
  const std::string bare = BuiltinSource(*window, kCallerPage, 0, platform);
  EXPECT_EQ(bare.find("export const self"), std::string::npos);
  EXPECT_NE(bare.find("export const MODE_PET"), std::string::npos);
  EXPECT_NE(bare.find("__web0Bind(\"window\")"), std::string::npos);

  const BuiltinModule* app = FindBuiltin("app");
  ASSERT_NE(app, nullptr);
  const std::string page = BuiltinSource(*app, kCallerPage, kCapWinRead,
                                         platform);
  EXPECT_NE(page.find("export const arg_li = __web0_m.arg_li;"),
            std::string::npos);
  EXPECT_NE(page.find("export const app_dir"), std::string::npos);
  EXPECT_NE(page.find("export const exe_dir"), std::string::npos);
  EXPECT_NE(page.find("export const version"), std::string::npos);
  EXPECT_EQ(page.find("loadPlugin"), std::string::npos);
  EXPECT_EQ(page.find("allow"), std::string::npos);
  // The main script sees the calls of 1606 and the constants.
  const std::string main =
      BuiltinSource(*app, kCallerMain, kCapWinRead, platform);
  EXPECT_NE(main.find("export const loadPlugin"), std::string::npos);
  EXPECT_NE(main.find("export const allow"), std::string::npos);
  EXPECT_NE(main.find("export const name"), std::string::npos);
  EXPECT_NE(main.find("export const version"), std::string::npos);
  // The main script opens a window and nothing more of `web0:window`.
  const std::string main_window =
      BuiltinSource(*window, kCallerMain, kCapWinCreate, platform);
  EXPECT_NE(main_window.find("export const open"), std::string::npos);
  EXPECT_EQ(main_window.find("export const bounds"), std::string::npos);
  EXPECT_EQ(main_window.find("export const self"), std::string::npos);
}

TEST(PluginBuiltin, TheNamesAreExact) {
  EXPECT_NE(FindBuiltin("app"), nullptr);
  // No substring match: `myapp` is no module of the client, and neither is
  // `win`.
  EXPECT_EQ(FindBuiltin("myapp"), nullptr);
  EXPECT_EQ(FindBuiltin("win"), nullptr);
  EXPECT_EQ(FindBuiltin("app2"), nullptr);
  EXPECT_EQ(FindBuiltin(""), nullptr);
}

TEST(PluginBuiltin, AMobileBuildHasNoWindow) {
  // `window` is a desktop module; `app` is on every platform.
  EXPECT_EQ(FindBuiltin("window", BuiltinPlatform::kMobile), nullptr);
  EXPECT_NE(FindBuiltin("app", BuiltinPlatform::kMobile), nullptr);
  const BuiltinModule* window =
      FindBuiltin("window", BuiltinPlatform::kDesktop);
  ASSERT_NE(window, nullptr);
  EXPECT_FALSE(IsBuiltinAvailable(*window, BuiltinPlatform::kMobile));
  EXPECT_TRUE(
      CropBuiltin(*window, kCallerPage, kCapWinRead, BuiltinPlatform::kMobile)
          .empty());
  EXPECT_TRUE(
      BuiltinSource(*window, kCallerPage, kCapWinRead, BuiltinPlatform::kMobile)
          .empty());
  // A mobile loader finds no builtin and no plugin of the name: the request
  // is a 404, not a module.
  EXPECT_TRUE(PluginHost::IsReservedName("window"));
  EXPECT_EQ(PluginHost::Get().Find("window"), nullptr);
  // `app` is served on the mobile build all the same.
  const BuiltinModule* app = FindBuiltin("app", BuiltinPlatform::kMobile);
  ASSERT_NE(app, nullptr);
  EXPECT_FALSE(BuiltinSource(*app, kCallerPage, 0, BuiltinPlatform::kMobile)
                   .empty());
}

TEST(PluginBuiltin, AGrantIsMissingUntilTheUiPublishesIt) {
  GrantReset();
  // No entry: no capability, never a default.
  EXPECT_EQ(GrantOfToken(1, 2), std::nullopt);
  EXPECT_EQ(GrantOfOrigin("app://localhost"), std::nullopt);

  GrantPublish(1, 2, 7, kCapWinRead | kCapWinWrite, "app://localhost");
  ASSERT_TRUE(GrantOfToken(1, 2).has_value());
  EXPECT_EQ(*GrantOfToken(1, 2), kCapWinRead | kCapWinWrite);
  // The synchronous `self()` of a page reads the window of the token here.
  EXPECT_EQ(GrantWindowOfToken(1, 2), 7);
  // One window of the origin: a worker resolves it.
  ASSERT_TRUE(GrantOfOrigin("app://localhost").has_value());
  EXPECT_EQ(*GrantOfOrigin("app://localhost"), kCapWinRead | kCapWinWrite);

  // A second window of the same origin: a worker has no window any more.
  GrantPublish(3, 4, 8, 0, "app://localhost");
  EXPECT_EQ(GrantOfOrigin("app://localhost"), std::nullopt);
  // Two entries of one window that disagree on the grant (a stale token) are
  // no answer either: a worker never gains a capability from one of them.
  GrantPublish(9, 10, 20, kCapWinRead, "app://stale");
  GrantPublish(11, 12, 20, kCapWinWrite, "app://stale");
  EXPECT_EQ(GrantOfOrigin("app://stale"), std::nullopt);
  GrantClear(9, 10);
  GrantClear(11, 12);
  // A navigation clears the grant of the frame that went. The other window of
  // the origin is still the one a worker resolves, with its own empty set.
  GrantClear(1, 2);
  EXPECT_EQ(GrantOfToken(1, 2), std::nullopt);
  EXPECT_EQ(GrantWindowOfToken(1, 2), std::nullopt);
  ASSERT_TRUE(GrantOfOrigin("app://localhost").has_value());
  EXPECT_EQ(*GrantOfOrigin("app://localhost"), 0u);
  // The second window goes too: the origin names no window at all.
  GrantClear(3, 4);
  EXPECT_EQ(GrantOfOrigin("app://localhost"), std::nullopt);

  // The window going clears every entry that named it.
  GrantPublish(5, 6, 9, kCapWinRead, "app://other");
  GrantPublish(7, 8, 9, kCapWinRead, "app://other");
  GrantClearWindow(9);
  EXPECT_EQ(GrantOfToken(5, 6), std::nullopt);
  EXPECT_EQ(GrantOfToken(7, 8), std::nullopt);
  EXPECT_EQ(GrantOfOrigin("app://other"), std::nullopt);
  GrantReset();
}

// The pure checks of 1303: what an operation asks, what a preset expands
// into, and what the platform has no way to make.
TEST(HostService, TheActionsOfTheWindowOpsNameTheirCapabilities) {
  EXPECT_EQ(WindowActionOf(WindowOpKind::kBoundsGet), WindowAction::kRead);
  EXPECT_EQ(WindowActionOf(WindowOpKind::kTitleGet), WindowAction::kRead);
  EXPECT_EQ(WindowActionOf(WindowOpKind::kIgnoreMouse), WindowAction::kShape);
  EXPECT_EQ(WindowActionOf(WindowOpKind::kShapeSet), WindowAction::kShape);
  EXPECT_EQ(WindowActionOf(WindowOpKind::kCreate), WindowAction::kCreate);
  for (const WindowOpKind kind :
       {WindowOpKind::kClose, WindowOpKind::kShow, WindowOpKind::kHide,
        WindowOpKind::kBoundsSet, WindowOpKind::kMove, WindowOpKind::kDrag,
        WindowOpKind::kTitleSet, WindowOpKind::kFocus,
        WindowOpKind::kMinimize, WindowOpKind::kMaximize,
        WindowOpKind::kRestore, WindowOpKind::kSet}) {
    EXPECT_EQ(WindowActionOf(kind), WindowAction::kWrite);
  }
  // The shape switches of a `set` want `win:shape` next to `win:write`, and
  // a caller that lacks either has the whole call refused.
  WindowOp plain;
  plain.kind = WindowOpKind::kSet;
  EXPECT_FALSE(WindowOpWantsShape(plain));
  WindowOp shaped = plain;
  shaped.shape_have = WEB0_PL_SHAPE_TRANSPARENT;
  EXPECT_TRUE(WindowOpWantsShape(shaped));
  WindowOp not_a_set = shaped;
  not_a_set.kind = WindowOpKind::kShapeSet;
  EXPECT_FALSE(WindowOpWantsShape(not_a_set));
}

TEST(HostService, ThePresetsExpandIntoTheirShapeBits) {
  uint32_t shape = 0;
  uint32_t shape_have = 0;
  bool skip_taskbar = false;
  EXPECT_EQ(ExpandWindowMode(WEB0_PL_MODE_NORMAL, &shape, &shape_have,
                             &skip_taskbar),
            WEB0_PL_OK);
  EXPECT_EQ(shape, 0u);
  EXPECT_EQ(shape_have, 0u);
  EXPECT_FALSE(skip_taskbar);
  EXPECT_EQ(ExpandWindowMode(WEB0_PL_MODE_TRANSPARENT, &shape, &shape_have,
                             &skip_taskbar),
            WEB0_PL_OK);
  EXPECT_EQ(shape, WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_TRANSPARENT);
  EXPECT_EQ(shape_have, WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_TRANSPARENT);
  EXPECT_FALSE(skip_taskbar);
  EXPECT_EQ(ExpandWindowMode(WEB0_PL_MODE_PET, &shape, &shape_have,
                             &skip_taskbar),
            WEB0_PL_OK);
  EXPECT_EQ(shape, WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_TRANSPARENT |
                       WEB0_PL_SHAPE_ON_TOP);
  EXPECT_EQ(shape_have, WEB0_PL_SHAPE_FRAMELESS | WEB0_PL_SHAPE_TRANSPARENT |
                            WEB0_PL_SHAPE_ON_TOP);
  // The pets and the tools live out of the task bar, where the platform has
  // one to stay out of.
  EXPECT_TRUE(skip_taskbar);
  EXPECT_EQ(ExpandWindowMode(WEB0_PL_MODE_FULLSCREEN, &shape, &shape_have,
                             &skip_taskbar),
            WEB0_PL_OK);
  EXPECT_EQ(shape, WEB0_PL_SHAPE_FULLSCREEN);
  EXPECT_EQ(shape_have, WEB0_PL_SHAPE_FULLSCREEN);
  EXPECT_FALSE(skip_taskbar);
  EXPECT_EQ(ExpandWindowMode(99, &shape, &shape_have, &skip_taskbar),
            WEB0_PL_ERR_ARG);
  // A platform with no task bar keeps no window out of it.
  EXPECT_EQ(SkipTaskbarStatus(0, true), WEB0_PL_ERR_UNSUPPORTED);
  EXPECT_EQ(SkipTaskbarStatus(WEB0_PL_WINCAP_SKIP_TASKBAR, true), WEB0_PL_OK);
  EXPECT_EQ(SkipTaskbarStatus(0, false), WEB0_PL_OK);
}

TEST(HostService, TheWindowOpsOf1303ReachTheUiThread) {
  ContextFixture fixture;
  for (const WindowOpKind kind :
       {WindowOpKind::kTitleGet, WindowOpKind::kTitleSet,
        WindowOpKind::kFocus, WindowOpKind::kMinimize,
        WindowOpKind::kMaximize, WindowOpKind::kRestore, WindowOpKind::kSet}) {
    fixture.Start(kind, &fixture.token);
    fixture.ui.runner_->RunPendingTasks();
    EXPECT_EQ(fixture.ui.last_op.kind, kind);
    web0_pl_status_t status = WEB0_PL_OK;
    HostResult result = fixture.Result(&status);
    EXPECT_EQ(status, WEB0_PL_OK);
    EXPECT_EQ(result.window_id, 5);
  }
  // The text a `title_get` asks for rides in the message of the result,
  // which the UI side borrows for the take of the call.
  fixture.ui.last_op.kind = WindowOpKind::kTitleGet;
}

TEST(HostService, ASetCarriesItsBoundsItsTitleAndItsShape) {
  ContextFixture fixture;
  WindowOp op;
  op.kind = WindowOpKind::kSet;
  op.window_id = 5;
  op.bounds = HostRect{3, 4, 500, 400};
  op.bounds_have = kEdgeAll;
  op.title = "pet";
  op.title_have = true;
  op.shape = WEB0_PL_SHAPE_TRANSPARENT;
  op.shape_have = WEB0_PL_SHAPE_TRANSPARENT;
  CallFixture call;
  ASSERT_EQ(HostService::Get().StartOp(fixture.id, std::move(op), &call.call,
                                       &fixture.token),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(fixture.ui.last_op.bounds.x, 3);
  EXPECT_EQ(fixture.ui.last_op.bounds.height, 400);
  EXPECT_EQ(fixture.ui.last_op.bounds_have, kEdgeAll);
  EXPECT_EQ(fixture.ui.last_op.title, "pet");
  EXPECT_TRUE(fixture.ui.last_op.title_have);
  EXPECT_EQ(fixture.ui.last_op.shape, WEB0_PL_SHAPE_TRANSPARENT);
  web0_pl_status_t status = WEB0_PL_OK;
  fixture.Result(&status);
  EXPECT_EQ(status, WEB0_PL_OK);
}

// The events of 1303 go through the slots of the events of 1302: one of a
// kind in flight, the latest wins.
TEST(HostService, TheEventsOf1303ShareTheSlotsOfTheEvents) {
  ContextFixture fixture;
  g_delivered = 0;
  g_last_kind = -1;
  LastTitle().clear();
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  const uint32_t mask = 1u << WEB0_PL_EVENT_READY | 1u << WEB0_PL_EVENT_TITLE |
                        1u << WEB0_PL_EVENT_UNRESPONSIVE;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.id, 5, mask, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_READY, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_TITLE, state, "hello");
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_TITLE, state, "pet");
  // One task per kind, whatever the count of the events.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 2u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 2);
  HostService::Get().Unsubscribe(fixture.id, subscription);
  fixture.runner->RunPendingTasks();
  // The title of the last one is the one the deliver saw.
  EXPECT_EQ(g_last_kind, WEB0_PL_EVENT_TITLE);
  EXPECT_EQ(LastTitle(), u"pet");
  // An unresponsive event after the subscription went reaches nothing.
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_UNRESPONSIVE, state);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 0u);
}

// 1605: a burst of moves while one task is in flight is one call of the
// callback, with the bounds of the last event.
TEST(HostService, TenThousandMovesAreOneDeliveryWithTheLastBounds) {
  ContextFixture fixture;
  g_delivered = 0;
  g_last_kind = -1;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.id, 5, 1u << WEB0_PL_EVENT_MOVED, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  for (int at = 0; at < 10000; ++at) {
    state.bounds = HostRect{at, at, 100, 100};
    HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  }
  // One task of the channel, whatever the count of the events: the page was
  // idle, and the event that lands is the last one (1605).
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 1);
  EXPECT_EQ(g_last_kind, WEB0_PL_EVENT_MOVED);
  EXPECT_EQ(LastBounds().x, 9999);
  EXPECT_EQ(LastBounds().width, 100);
  HostService::Get().Unsubscribe(fixture.id, subscription);
  fixture.runner->RunPendingTasks();
}

// 1605: focused and blurred are one channel of state: the callback hears the
// last state, and the one between never lands.
TEST(HostService, FocusAndBlurAreOneChannelOfState) {
  ContextFixture fixture;
  g_delivered = 0;
  g_last_kind = -1;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  const uint32_t mask =
      1u << WEB0_PL_EVENT_FOCUSED | 1u << WEB0_PL_EVENT_BLURRED;
  ASSERT_EQ(
      HostService::Get().Subscribe(fixture.id, 5, mask, cb, &subscription),
      WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_FOCUSED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_BLURRED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_FOCUSED, state);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 1);
  // The window is focused: the state the last event names.
  EXPECT_EQ(g_last_kind, WEB0_PL_EVENT_FOCUSED);
  HostService::Get().Unsubscribe(fixture.id, subscription);
  fixture.runner->RunPendingTasks();
}

// 1605: the runtime has a cap of mergeable event deliveries; an event that
// finds it full drops the oldest mergeable slot, whose task runs and delivers
// nothing.
TEST(HostService, TheCapDropsTheOldestMergeableEvent) {
  CapFixture fixture;
  const uint32_t mask =
      1u << WEB0_PL_EVENT_MOVED | 1u << WEB0_PL_EVENT_RESIZED |
      1u << WEB0_PL_EVENT_FOCUSED | 1u << WEB0_PL_EVENT_SHOWN |
      1u << WEB0_PL_EVENT_TITLE;
  // 820 subscriptions of five channels are 4100 slots, over the cap of 4096.
  constexpr uint64_t kSubCount = 820;
  constexpr uint64_t kChannelCount = 5;
  for (uint64_t at = 1; at <= kSubCount; ++at) {
    ASSERT_NE(fixture.SubscribeAt(mask, at), 0u);
  }
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  state.bounds = HostRect{111, 0, 0, 0};
  // One event of each kind: every subscription posts one task per channel,
  // and the last four of the title channel find the cap full, so the oldest
  // four slots (the moved channel of the first subscriptions) go.
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_RESIZED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_FOCUSED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_SHOWN, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_TITLE, state, "t");
  // Every slot posted a task, the four tombstones included: the cap counts
  // the deliveries that wait, not the tasks.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), kSubCount * kChannelCount);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(DeliveredRecords().size(), kEventDeliverMax);
  // The four that delivered nothing are the moved slots of the first four
  // subscriptions: the oldest posts of the run.
  ASSERT_GE(DeliveredRecords().size(), kSubCount - 4);
  EXPECT_EQ(DeliveredRecords()[0].subscription, 5u);
  EXPECT_EQ(DeliveredRecords()[0].kind, WEB0_PL_EVENT_MOVED);
  EXPECT_EQ(DeliveredRecords()[0].x, 111);
  int moved = 0;
  for (const DeliveredRecord& record : DeliveredRecords()) {
    if (record.kind == WEB0_PL_EVENT_MOVED) {
      ++moved;
      EXPECT_GT(record.subscription, 4u);
    }
  }
  EXPECT_EQ(moved, static_cast<int>(kSubCount - 4));
}

// 1605: a slot the cap marked dropped is live again when its channel gets a
// new event, and the task that was queued delivers the new state.
TEST(HostService, ARevivedSlotDeliversTheNewState) {
  CapFixture fixture;
  const uint32_t mask =
      1u << WEB0_PL_EVENT_MOVED | 1u << WEB0_PL_EVENT_RESIZED |
      1u << WEB0_PL_EVENT_FOCUSED | 1u << WEB0_PL_EVENT_SHOWN |
      1u << WEB0_PL_EVENT_TITLE;
  constexpr uint64_t kSubCount = 820;
  for (uint64_t at = 1; at <= kSubCount; ++at) {
    ASSERT_NE(fixture.SubscribeAt(mask, at), 0u);
  }
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  state.bounds = HostRect{111, 0, 0, 0};
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_RESIZED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_FOCUSED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_SHOWN, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_TITLE, state, "t");
  const size_t tasks = fixture.runner->NumPendingTasks();
  ASSERT_EQ(tasks, kSubCount * 5);
  // A new state of the channel the cap dropped: the slot waits already, so
  // no task is added, and the task delivers the new state.
  state.bounds = HostRect{1234, 0, 0, 0};
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), tasks);
  DeliveredRecords().clear();
  fixture.runner->RunPendingTasks();
  ASSERT_EQ(DeliveredRecords().size(), kSubCount * 5);
  // The four tasks that were tombstones deliver now, with the state that
  // revived them, and they are the first of the queue.
  for (uint64_t at = 0; at < 4; ++at) {
    EXPECT_EQ(DeliveredRecords()[at].subscription, at + 1);
    EXPECT_EQ(DeliveredRecords()[at].kind, WEB0_PL_EVENT_MOVED);
    EXPECT_EQ(DeliveredRecords()[at].x, 1234);
  }
  int moved = 0;
  for (const DeliveredRecord& record : DeliveredRecords()) {
    if (record.kind == WEB0_PL_EVENT_MOVED) {
      ++moved;
      EXPECT_EQ(record.x, 1234);
    }
  }
  EXPECT_EQ(moved, static_cast<int>(kSubCount));
}

// 1605: the events of a sequential kind keep one task each: ready never
// merges with the one before it, and the cap never drops it.
TEST(HostService, ASequentialEventNeverMergesOrDrops) {
  ContextFixture fixture;
  g_delivered = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.id, 5, 1u << WEB0_PL_EVENT_READY, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  // Past the cap of the mergeable events: every one of these still has a
  // task of its own.
  constexpr int kCount = 4200;
  for (int at = 0; at < kCount; ++at) {
    HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_READY, state);
  }
  EXPECT_EQ(fixture.runner->NumPendingTasks(), static_cast<size_t>(kCount));
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, kCount);
  HostService::Get().Unsubscribe(fixture.id, subscription);
  fixture.runner->RunPendingTasks();
}

// 1605: a runtime whose deliveries are all sequential has nothing mergeable
// for the cap to drop: a mergeable event that arrives still goes.
TEST(HostService, AMergeableEventGoesPastACapOfSequentialOnes) {
  ContextFixture fixture;
  g_delivered = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.id, 5,
                1u << WEB0_PL_EVENT_READY | 1u << WEB0_PL_EVENT_MOVED, cb,
                &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  constexpr int kCount = 4200;
  for (int at = 0; at < kCount; ++at) {
    HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_READY, state);
  }
  EXPECT_EQ(fixture.runner->NumPendingTasks(), static_cast<size_t>(kCount));
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.runner->NumPendingTasks(),
            static_cast<size_t>(kCount) + 1);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, kCount + 1);
  HostService::Get().Unsubscribe(fixture.id, subscription);
  fixture.runner->RunPendingTasks();
}

// The close ask of 1303: a window with no close subscriber closes at once,
// under the call.
TEST(HostService, ACloseAskWithoutSubscribersClosesAtOnce) {
  ContextFixture fixture;
  bool decided = false;
  bool allowed = true;
  HostWindowState state;
  HostService::Get().RequestClose(
      5, 3, state, base::BindOnce(
                        [](bool* decided, bool* allowed, bool ok) {
                          *decided = true;
                          *allowed = ok;
                        },
                        &decided, &allowed));
  EXPECT_TRUE(decided);
  EXPECT_TRUE(allowed);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 0u);
}

// The done of an ask that nobody can prevent is the caller's: it runs outside
// the lock of the service, where a callback that calls back into it cannot
// deadlock (1303).
TEST(HostService, ACloseAskWithoutSubscribersRunsItsDoneOutsideTheLock) {
  ContextFixture fixture;
  size_t calls = 0;
  bool ran = false;
  HostWindowState state;
  HostService::Get().RequestClose(
      5, 3, state,
      base::BindOnce(
          [](size_t* calls, bool* ran, bool ok) {
            *calls = HostService::Get().CallCount();
            *ran = ok;
          },
          &calls, &ran));
  EXPECT_TRUE(ran);
  EXPECT_EQ(calls, 0u);
}

// A close subscriber holds the window: the ask waits for its callback, and
// the prevent of the callback keeps the window.
TEST(HostService, ACloseSubscriberThatPreventsKeepsTheWindow) {
  ContextFixture fixture;
  g_sub_drops = 0;
  g_delivered = 0;
  g_close_prevent = true;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.id, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  bool decided = false;
  bool allowed = true;
  HostWindowState state;
  HostService::Get().RequestClose(
      5, 3, state, base::BindOnce(
                        [](bool* decided, bool* allowed, bool ok) {
                          *decided = true;
                          *allowed = ok;
                        },
                        &decided, &allowed));
  // Nothing decided the ask yet: the callback of the subscriber has not run.
  EXPECT_FALSE(decided);
  // The deadline waits apart from the callback (1303).
  EXPECT_EQ(fixture.ui.delayed_li.size(), 1u);
  // The callback runs on the runner of the context, and it prevents the
  // close: the deliver of the test marks the ask prevented.
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 1);
  EXPECT_NE(g_last_request, 0u);
  EXPECT_EQ(g_last_kind, WEB0_PL_EVENT_CLOSE);
  // The last callback having run is reported to the UI thread, which decides
  // before the deadline.
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_TRUE(decided);
  EXPECT_FALSE(allowed);
  EXPECT_EQ(fixture.ui.delayed_li.size(), 1u);
  EXPECT_EQ(g_sub_drops, 0);
  g_close_prevent = false;
  HostService::Get().Unsubscribe(fixture.id, subscription);
  fixture.runner->RunPendingTasks();
}

// A close subscriber that lets the window go: the ask decides for the close
// once the last callback ran, and before the deadline.
TEST(HostService, ACloseSubscriberWithoutAPreventLetsTheWindowGo) {
  ContextFixture fixture;
  g_close_prevent = false;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.id, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  bool decided = false;
  bool allowed = false;
  HostWindowState state;
  HostService::Get().RequestClose(
      5, 3, state, base::BindOnce(
                        [](bool* decided, bool* allowed, bool ok) {
                          *decided = true;
                          *allowed = ok;
                        },
                        &decided, &allowed));
  fixture.runner->RunPendingTasks();
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_TRUE(decided);
  EXPECT_TRUE(allowed);
  // The callback decided the ask; the deadline never ran.
  EXPECT_EQ(fixture.ui.delayed_li.size(), 1u);
  HostService::Get().Unsubscribe(fixture.id, subscription);
  fixture.runner->RunPendingTasks();
}

// A subscriber that never answers keeps the window no longer than the
// deadline of the ask.
TEST(HostService, ACloseAskTimesOutAndCloses) {
  ContextFixture fixture;
  g_close_prevent = false;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.id, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  bool decided = false;
  bool allowed = false;
  HostWindowState state;
  HostService::Get().RequestClose(
      5, 3, state, base::BindOnce(
                        [](bool* decided, bool* allowed, bool ok) {
                          *decided = true;
                          *allowed = ok;
                        },
                        &decided, &allowed));
  // The callback of the subscriber never runs: only the deadline decides, for
  // the close, since nobody prevented anything (1303).
  fixture.ui.RunDelayedTasks();
  EXPECT_TRUE(decided);
  EXPECT_TRUE(allowed);
  EXPECT_TRUE(fixture.ui.delayed_li.empty());
  HostService::Get().Unsubscribe(fixture.id, subscription);
  fixture.runner->RunPendingTasks();
}

// A UI that refuses the deadline of a close ask decides it at once, as if the
// deadline came first: no subscriber that answered so far prevented it
// (1303).
TEST(HostService, ACloseAskTheUiRefusesDecidesAtOnce) {
  ContextFixture fixture;
  g_close_prevent = false;
  g_delivered = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.id, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  fixture.ui.refuse_post = true;
  bool decided = false;
  bool allowed = false;
  HostWindowState state;
  HostService::Get().RequestClose(
      5, 3, state, base::BindOnce(
                        [](bool* decided, bool* allowed, bool ok) {
                          *decided = true;
                          *allowed = ok;
                        },
                        &decided, &allowed));
  EXPECT_TRUE(decided);
  EXPECT_TRUE(allowed);
  // The delivery was posted before the refusal; it finds the ask decided.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 0);
  fixture.ui.refuse_post = false;
  HostService::Get().Unsubscribe(fixture.id, subscription);
  fixture.runner->RunPendingTasks();
}

// The deliver of a close ask that prevents: the ask the event carried is
// marked, as the prevent of a page does.
TEST(HostService, ACloseAskCarriesItsRequest) {
  ContextFixture fixture;
  ContextRecord info;
  info.kind = CallerKind::kPage;
  info.origin = "https://test";
  info.sink.runner = fixture.runner;
  info.sink.deliver = &DeliverClosePrevent;
  const uint64_t id = HostService::Get().RegisterContext(std::move(info));
  g_close_callbacks = 0;
  g_close_request = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(id, 5, 1u << WEB0_PL_EVENT_CLOSE, cb,
                                         &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  bool decided = false;
  bool allowed = true;
  HostWindowState state;
  HostService::Get().RequestClose(
      5, 3, state, base::BindOnce(
                        [](bool* decided, bool* allowed, bool ok) {
                          *decided = true;
                          *allowed = ok;
                        },
                        &decided, &allowed));
  fixture.runner->RunPendingTasks();
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_TRUE(decided);
  EXPECT_FALSE(allowed);
  EXPECT_EQ(fixture.ui.delayed_li.size(), 1u);
  HostService::Get().UnregisterContext(id);
  fixture.runner->RunPendingTasks();
}

}  // namespace

}  // namespace
}  // namespace web0
