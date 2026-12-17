// The host of the plugin modules on its own: a library loads, its name registers
// once, a second path of the same file is not loaded again, the futures of an
// async function coalesce their wakes and go with their context (0306), and the
// channels of the callbacks of the page run on the sequence of theirs (0308).
#include <algorithm>
#include <atomic>
#include <cstdint>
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
#include "web0/plugin/test_support.h"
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
  ASSERT_EQ(plugin->fn_li.size(), 4u);
  EXPECT_EQ(plugin->fn_li[0].name, "add");
  EXPECT_EQ(plugin->fn_li[1].name, "greet");
  EXPECT_EQ(plugin->fn_li[2].name, "fill");
  EXPECT_EQ(plugin->fn_li[3].name, "later");
  // A buffer to write is an argument the host takes (0305).
  const PluginFunction& fill = plugin->fn_li[2];
  EXPECT_EQ(fill.arg_tag_li,
            std::vector<web0_pl_tag_t>(
                {WEB0_PL_TAG_BUF_MUT, WEB0_PL_TAG_U32}));
  EXPECT_EQ(fill.arg_name_li, std::vector<std::string>({"bytes", "value"}));
  EXPECT_EQ(fill.ret_tag, WEB0_PL_TAG_U32);

  // An async function is a descriptor like the others, and its value is a
  // future the host makes a Promise of (0306).
  const PluginFunction& later = plugin->fn_li[3];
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

  // The resource type came through with its name and its drop (0304), and
  // the table of the process finds it by the address the plugin named.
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

// The static entries of the engine (1401): they join the one table the
// loaded libraries join, without a library of their own.

// The entry of a static plugin of the test, whose name and table alone are
// read. `FakeDemoCall` is the entry of the one function the registration
// names: the descriptor has to carry one, and the host reads no call of it.
web0_pl_status_t FakeDemoCall(web0_pl_env_t /* env */,
                              const web0_pl_slot_t* /* arg_li */,
                              uint32_t /* argc */,
                              web0_pl_slot_t* /* ret */) {
  return WEB0_PL_OK;
}

web0_pl_status_t FakeDemoRegister(const web0_pl_host_t* host) {
  static const web0_pl_tag_t tag_li[] = {WEB0_PL_TAG_U32, WEB0_PL_TAG_U32};
  web0_pl_fn_desc_t desc = {};
  desc.abi_version = WEB0_PL_ABI_VERSION;
  desc.struct_size = sizeof(desc);
  desc.name = "add";
  desc.arg_tag_li = tag_li;
  desc.argc = 2;
  desc.ret_tag = WEB0_PL_TAG_U32;
  desc.entry = &FakeDemoCall;
  return host->add_fn(host, &desc);
}

int FakeDemoEntry(const web0_pl_host_t* /* host */, web0_pl_plugin_t* out) {
  out->abi_version = WEB0_PL_ABI_VERSION;
  out->struct_size = sizeof(*out);
  out->plugin_name = "demo";
  out->register_fn = &FakeDemoRegister;
  return WEB0_PL_OK;
}

// The same entry with no registration: the table carries the plugin alone.
int FakeExampleEntry(const web0_pl_host_t* /* host */,
                     web0_pl_plugin_t* out) {
  out->abi_version = WEB0_PL_ABI_VERSION;
  out->struct_size = sizeof(*out);
  out->plugin_name = "example";
  return WEB0_PL_OK;
}

// An entry that names its plugin after a module of the client.
int FakeWindowEntry(const web0_pl_host_t* /* host */, web0_pl_plugin_t* out) {
  out->abi_version = WEB0_PL_ABI_VERSION;
  out->struct_size = sizeof(*out);
  out->plugin_name = "window";
  return WEB0_PL_OK;
}

TEST(PluginHost, AStaticEntryJoinsTheTable) {
  const size_t before = PluginHost::Get().plugin_li().size();
  PluginHost::Get().LoadStatic("demo", &FakeDemoEntry);
  const Plugin* demo = PluginHost::Get().Find("demo");
  ASSERT_NE(demo, nullptr);
  // No library stands behind a static entry: the plugin joined the table
  // the libraries join, and it registered what its table carried.
  EXPECT_EQ(demo->library, nullptr);
  ASSERT_EQ(demo->fn_li.size(), 1u);
  EXPECT_EQ(demo->fn_li[0].name, "add");
  EXPECT_EQ(demo->context_created, nullptr);
  EXPECT_EQ(demo->context_destroyed, nullptr);
  // One entry joined the table of the process, and it is the one `Find`
  // answers.
  EXPECT_EQ(PluginHost::Get().plugin_li().size(), before + 1);
}

TEST(PluginHost, AStaticNameIsLoadedOnce) {
  // The entry of the name, whatever test ran before: the registration of
  // the test's own is refused when the name is taken already, and the
  // first `Find` answers the entry that holds it either way.
  PluginHost::Get().LoadStatic("demo", &FakeDemoEntry);
  const Plugin* demo = PluginHost::Get().Find("demo");
  ASSERT_NE(demo, nullptr);
  const size_t before = PluginHost::Get().plugin_li().size();
  // A name the table holds answers a Load before any path is resolved: the
  // static entry stays, and no library is looked for to displace it.
  PluginHost::Get().Load({"demo"}, base::FilePath());
  EXPECT_EQ(PluginHost::Get().Find("demo"), demo);
  // The static side refuses the name the same way.
  PluginHost::Get().LoadStatic("demo", &FakeDemoEntry);
  EXPECT_EQ(PluginHost::Get().Find("demo"), demo);
  // Still one entry of the name, whatever the door it knocked on.
  EXPECT_EQ(PluginHost::Get().plugin_li().size(), before);
}

TEST(PluginHost, AStaticEntryOfAReservedNameIsRefused) {
  const size_t before = PluginHost::Get().plugin_li().size();
  // The host declares the plugin "foo"; the entry answers "window", a
  // module of the client: the name the table keeps is the one the entry
  // self-reports, and neither name joins the table.
  PluginHost::Get().LoadStatic("foo", &FakeWindowEntry);
  EXPECT_EQ(PluginHost::Get().Find("foo"), nullptr);
  EXPECT_EQ(PluginHost::Get().Find("window"), nullptr);
  EXPECT_EQ(PluginHost::Get().plugin_li().size(), before);
}

TEST(PluginHost, AStaticEntryAndALibraryShareOneTable) {
  base::FilePath exe_dir;
  ASSERT_TRUE(base::PathService::Get(base::DIR_EXE, &exe_dir));
  const std::string example = exe_dir.AppendASCII("web0_example.so").value();
  // Library first: the plugin of the library holds the name, and a static
  // entry of the same name is refused. The entry of the library stays what
  // it was.
  PluginHost::Get().Load({example}, base::FilePath());
  const Plugin* library = PluginHost::Get().Find("example");
  ASSERT_NE(library, nullptr);
  EXPECT_NE(library->library, nullptr);
  const size_t before = PluginHost::Get().plugin_li().size();
  PluginHost::Get().LoadStatic("example", &FakeExampleEntry);
  EXPECT_EQ(PluginHost::Get().Find("example"), library);
  EXPECT_EQ(PluginHost::Get().plugin_li().size(), before);
  EXPECT_NE(PluginHost::Get().Find("example")->library, nullptr);

  // Reverse, at a table of the test's own: the static entry joins first,
  // and the library that names itself the same after it is refused by name
  // before anything of it registers — no library enters. The test takes
  // its own host, so the table of the process keeps what it had.
  {
    PluginHost host;
    host.LoadStatic("example", &FakeExampleEntry);
    const Plugin* static_entry = host.Find("example");
    ASSERT_NE(static_entry, nullptr);
    EXPECT_EQ(static_entry->library, nullptr);
    host.Load({example}, base::FilePath());
    EXPECT_EQ(host.Find("example"), static_entry);
    EXPECT_EQ(static_entry->library, nullptr);
    EXPECT_EQ(host.plugin_li().size(), 1u);
  }
  // The table of the process took nothing from the host of the test.
  EXPECT_EQ(PluginHost::Get().plugin_li().size(), before);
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
  desc.struct_size = sizeof(web0_pl_fn_desc_t);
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
  FastOf(&desc, /*method=*/false, &fn);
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
  FastOf(&other_desc, /*method=*/false, &other);
  EXPECT_EQ(other.c_fn.GetTypeInfo(), info);
  EXPECT_EQ(other.c_fn.GetAddress(),
            reinterpret_cast<void*>(&FastEntryOfAnotherTest));
  EXPECT_EQ(fn.c_fn.GetAddress(), reinterpret_cast<void*>(&FastEntryOfTest));
}

TEST(PluginFast, AFunctionWithoutArgumentsAndAMethodGetABinding) {
  PluginFunction fn;
  // A function without arguments carries the receiver and the options alone.
  const web0_pl_fn_desc_t none_desc = FastDescOf(nullptr, 0, WEB0_PL_TAG_U32);
  FastOf(&none_desc, /*method=*/false, &fn);
  EXPECT_EQ(fn.fast_entry, reinterpret_cast<void*>(&FastEntryOfTest));
  const v8::CFunctionInfo* none_info = fn.c_fn.GetTypeInfo();
  ASSERT_NE(none_info, nullptr);
  EXPECT_EQ(none_info->ArgumentCount(), 1u);
  EXPECT_TRUE(none_info->HasOptions());
  // A method names the receiver in tag 0, and the host binds the thunk that
  // unwraps it: the signature is the receiver, the one argument and the
  // options.
  static const web0_pl_tag_t res_li[] = {WEB0_PL_TAG_RES, WEB0_PL_TAG_U32};
  const web0_pl_fn_desc_t method_desc = FastDescOf(res_li, 2, WEB0_PL_TAG_U32);
  PluginFunction method;
  FastOf(&method_desc, /*method=*/true, &method);
  EXPECT_EQ(method.fast_entry, reinterpret_cast<void*>(&FastEntryOfTest));
  // The binding is the thunk of the host, not the entry of the plugin.
  EXPECT_NE(method.c_fn.GetAddress(), method.fast_entry);
  const v8::CFunctionInfo* info = method.c_fn.GetTypeInfo();
  ASSERT_NE(info, nullptr);
  EXPECT_EQ(info->ArgumentCount(), 2u);
  EXPECT_TRUE(info->HasOptions());
  EXPECT_EQ(info->ArgumentInfo(0).GetType(), v8::CTypeInfo::Type::kV8Value);
  EXPECT_EQ(info->ArgumentInfo(1).GetType(), v8::CTypeInfo::Type::kFloat64);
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
  desc.struct_size = sizeof(web0_pl_fn_desc_t);
  desc.name = "probe";
  desc.arg_tag_li = tag_li;
  desc.argc = argc;
  desc.ret_tag = ret;
  desc.entry = &ReadFunctionEntry;
  desc.fast_entry = fast_entry;
  return desc;
}

TEST(PluginFast, ReadFunctionChecksTheShapeOfAFastTail) {
  PluginFunction fn;
  // A function without arguments carries the receiver and the options alone,
  // which the fast call takes.
  const web0_pl_fn_desc_t none_desc =
      FullDescOf(nullptr, 0, WEB0_PL_TAG_U32,
                 reinterpret_cast<void*>(&FastEntryOfTest));
  EXPECT_TRUE(ReadFunction(&none_desc, /*method=*/false, &fn));
  EXPECT_EQ(fn.fast_entry, reinterpret_cast<void*>(&FastEntryOfTest));
  EXPECT_NE(fn.c_fn.GetAddress(), nullptr);
  // A method names its receiver in tag 0, and registers with its binding too.
  static const web0_pl_tag_t res_li[] = {WEB0_PL_TAG_RES, WEB0_PL_TAG_U32};
  const web0_pl_fn_desc_t method_desc =
      FullDescOf(res_li, 2, WEB0_PL_TAG_U32,
                 reinterpret_cast<void*>(&FastEntryOfTest));
  PluginFunction method;
  EXPECT_TRUE(ReadFunction(&method_desc, /*method=*/true, &method));
  EXPECT_EQ(method.fast_entry, reinterpret_cast<void*>(&FastEntryOfTest));
  EXPECT_NE(method.c_fn.GetAddress(), nullptr);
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
    FastOf(&desc, /*method=*/false, &fn);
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
  FastOf(&desc, /*method=*/false, &fn);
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

// The wakes of one future from many threads coalesce into one poll, and a
// settle under them loses none and leaves nothing behind.
TEST(PluginAsync, WakesOfManyThreadsCoalesceAndTheSettleLosesNone) {
  AsyncFixture fixture;
  const uint64_t id = fixture.Add();
  ASSERT_NE(id, 0u);
  constexpr int kThreads = 8;
  constexpr int kWakes = 1000;
  base::WaitableEvent start(base::WaitableEvent::ResetPolicy::MANUAL,
                            base::WaitableEvent::InitialState::NOT_SIGNALED);
  std::vector<std::thread> thread_li;
  thread_li.reserve(kThreads);
  for (int at = 0; at < kThreads; ++at) {
    thread_li.emplace_back([&start, id]() {
      start.Wait();
      for (int wake = 0; wake < kWakes; ++wake) {
        AsyncTable::Wake(id);
      }
    });
  }
  start.Signal();
  for (std::thread& thread : thread_li) {
    thread.join();
  }
  // One entry, one posted poll, whatever the number of wakes.
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 1u);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(fixture.polls, 1);
  // The settle takes the entry out, and a wake after it names nothing.
  fixture.table.Settle(id);
  EXPECT_EQ(fixture.table.size(), 0u);
  AsyncTable::Wake(id);
  EXPECT_EQ(fixture.runner->NumPendingTasks(), 0u);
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
  // The close marks the channel: no call runs, and each queued task drops its
  // descriptor once when the sequence runs it.
  fixture.table.Close(nullptr);
  EXPECT_EQ(fixture.runs, 0);
  EXPECT_EQ(fixture.calls, 0);
  fixture.runner->RunPendingTasks();
  EXPECT_EQ(fixture.runs, 0);
  EXPECT_EQ(fixture.calls, 0);
  EXPECT_EQ(fixture.drops, 2);
  EXPECT_EQ(g_channel_wakes, 0);
  // A channel of a closed context is closed.
  web0_pl_channel_desc_t desc = fixture.Start();
  EXPECT_EQ(PostChannel(fixture.id, desc, waker), WEB0_PL_ERR_CLOSED);
  desc.drop(desc.data);
}

// The wakes of the burst, naming the call they hear of.
std::vector<uint64_t>& ChannelWakeRecords() {
  static base::NoDestructor<std::vector<uint64_t>> records;
  return *records;
}

void RecordChannelWake(uint64_t ctx) {
  ChannelWakeRecords().push_back(ctx);
}

// A burst of one channel arrives in the order the posts made, and every call
// drops its descriptor once.
TEST(PluginCallback, ABurstOfCallsRunsInOrderAndDropsOnce) {
  constexpr int kCalls = 10000;
  auto alive = std::make_shared<std::atomic<bool>>(true);
  auto runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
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
  ChannelWakeRecords().clear();
  // The waker of each call names it, and the run wakes it once, in order.
  for (int at = 0; at < kCalls; ++at) {
    const web0_pl_waker_t waker = {static_cast<uint64_t>(at + 1),
                                   &RecordChannelWake};
    ASSERT_EQ(
        PostChannel(id, ChannelDescOf(new ChannelProbe{&runs, &drops}), waker),
        WEB0_PL_OK);
  }
  EXPECT_EQ(runner->NumPendingTasks(), static_cast<size_t>(kCalls));
  runner->RunPendingTasks();
  EXPECT_EQ(calls, kCalls);
  EXPECT_EQ(runs, kCalls);
  EXPECT_EQ(drops, kCalls);
  ASSERT_EQ(ChannelWakeRecords().size(), static_cast<size_t>(kCalls));
  for (int at = 0; at < kCalls; ++at) {
    EXPECT_EQ(ChannelWakeRecords()[at], static_cast<uint64_t>(at + 1));
  }
  table.Close(nullptr);
}

// The drop of a channel on another thread marks it and posts the reset of its
// function to the sequence: the dropping thread touches no V8 global.
TEST(PluginCallback, ADropOnAnotherThreadResetsTheFunctionOnTheSequence) {
  auto alive = std::make_shared<std::atomic<bool>>(true);
  auto runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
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
  constexpr int kCalls = 3;
  int runs = 0;
  int drops = 0;
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  for (int at = 0; at < kCalls; ++at) {
    ASSERT_EQ(PostChannel(id, ChannelDescOf(new ChannelProbe{&runs, &drops}),
                          waker),
              WEB0_PL_OK);
  }
  std::thread drop([id]() { EXPECT_TRUE(DropChannel(id)); });
  drop.join();
  // The calls and one reset wait on the sequence, and nothing ran before it.
  EXPECT_EQ(runner->NumPendingTasks(), static_cast<size_t>(kCalls) + 1);
  EXPECT_EQ(runs, 0);
  EXPECT_EQ(drops, 0);
  runner->RunPendingTasks();
  EXPECT_EQ(runs, 0);
  EXPECT_EQ(drops, kCalls);
  table.Close(nullptr);
}

// The drop of a channel on another thread and the close of its context on this
// one: every call that did not run drops once, and no function is left.
TEST(PluginCallback, ADropAndTheCloseOfTheContextDropEveryCallOnce) {
  auto alive = std::make_shared<std::atomic<bool>>(true);
  auto runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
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
  constexpr int kCalls = 4000;
  int runs = 0;
  int drops = 0;
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  for (int at = 0; at < kCalls; ++at) {
    ASSERT_EQ(PostChannel(id, ChannelDescOf(new ChannelProbe{&runs, &drops}),
                          waker),
              WEB0_PL_OK);
  }
  base::WaitableEvent start(base::WaitableEvent::ResetPolicy::MANUAL,
                            base::WaitableEvent::InitialState::NOT_SIGNALED);
  std::thread drop([&start, id]() {
    start.Wait();
    DropChannel(id);
  });
  start.Signal();
  table.Close(nullptr);
  drop.join();
  runner->RunPendingTasks();
  EXPECT_EQ(runs, 0);
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(drops, kCalls);
  EXPECT_EQ(table.size(), 0u);
}

TEST(PluginCallback, ADroppedChannelCancelsItsCallsAndAnswersClosed) {
  ChannelFixture fixture;
  ASSERT_NE(fixture.id, 0u);
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  EXPECT_EQ(PostChannel(fixture.id, fixture.Start(), waker), WEB0_PL_OK);
  EXPECT_TRUE(DropChannel(fixture.id));
  EXPECT_FALSE(DropChannel(fixture.id));
  // The drop and the call are two tasks of the sequence: the call meets a
  // closed channel, and the descriptor drops once.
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

TEST(PluginCallback, ACloseThatTakesTheCallLeavesItsDescriptorWithThePlugin) {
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
  // The close runs under the post and takes the call: the call never runs, the
  // sequence took nothing, and the descriptor goes back to the plugin, which
  // frees it on the thread that posted the call. No thread of the context
  // would run a drop.
  runner->set_before_post(base::BindOnce(
      [](ChannelTable* table) { table->Close(nullptr); }, &table));
  int runs = 0;
  int drops = 0;
  web0_pl_channel_desc_t desc = ChannelDescOf(new ChannelProbe{&runs, &drops});
  const web0_pl_waker_t waker = {7, &CountChannelWake};
  g_channel_wakes = 0;
  EXPECT_EQ(PostChannel(id, desc, waker), WEB0_PL_ERR_CLOSED);
  EXPECT_EQ(runs, 0);
  EXPECT_EQ(drops, 0);
  EXPECT_EQ(calls, 0);
  EXPECT_EQ(g_channel_wakes, 0);
  EXPECT_EQ(table.size(), 0u);
  desc.drop(desc.data);
  EXPECT_EQ(drops, 1);
}

TEST(PluginCallback, AFrameReleasesTheSlotDataOfTheCall) {
  TextArena text;
  std::vector<std::shared_ptr<v8::BackingStore>> buf_li;
  PluginHandle handle(nullptr);
  BufferTable buffer(nullptr);
  const TextArena::Mark mark = text.mark();
  {
    RetainFrame frame(text, buf_li, handle, buffer);
    // The slots a call of a channel keeps: the text of a string and the store
    // of a buffer, both of the call alone.
    EXPECT_EQ(text.Add("a text of the call"), "a text of the call");
    buf_li.push_back(nullptr);
  }
  EXPECT_EQ(text.mark().page, mark.page);
  EXPECT_EQ(text.mark().at, mark.at);
  EXPECT_TRUE(buf_li.empty());
}

TEST(TextArena, ALongTextGetsAPageOfItsOwn) {
  TextArena text;
  const std::string long_text(100 * 1024, 'x');
  const TextArena::Mark mark = text.mark();
  EXPECT_EQ(text.Add(long_text), long_text);
  EXPECT_EQ(text.Add("short"), "short");
  // The call is over: the page of the long text went with it, and the cursor is
  // where the call found it.
  text.Reset(mark);
  EXPECT_EQ(text.mark().page, mark.page);
  EXPECT_EQ(text.mark().at, mark.at);
  EXPECT_EQ(text.Add(long_text), long_text);
}

TEST(BufferTable, BorrowsAndPinsOfOneStore) {
  BufferTable table(nullptr);
  // The bytes are only an address to the table: no backing store is made.
  const std::shared_ptr<v8::BackingStore> store(
      reinterpret_cast<v8::BackingStore*>(uintptr_t{0x100}),
      [](v8::BackingStore*) {});
  const void* bytes = store.get();
  const size_t mark = table.EnterCall();
  // A shared borrow repeats, and no exclusive one aliases it.
  EXPECT_TRUE(table.Borrow(bytes, /*exclusive=*/false));
  EXPECT_TRUE(table.Borrow(bytes, /*exclusive=*/false));
  EXPECT_FALSE(table.Borrow(bytes, /*exclusive=*/true));
  table.LeaveCall(mark);
  // An exclusive borrow is alone, and the call gives it back.
  EXPECT_TRUE(table.Borrow(bytes, /*exclusive=*/true));
  EXPECT_FALSE(table.Borrow(bytes, /*exclusive=*/false));
  table.LeaveCall(mark);
  // A pin outlives the call that took it: it refuses an exclusive borrow, not a
  // shared one, and the store is free again once it goes.
  const web0_pl_buf_pin_t pin = table.Pin(store);
  EXPECT_NE(pin, 0u);
  EXPECT_FALSE(table.Borrow(bytes, /*exclusive=*/true));
  EXPECT_TRUE(table.Borrow(bytes, /*exclusive=*/false));
  table.LeaveCall(mark);
  table.Unpin(pin);
  EXPECT_TRUE(table.Borrow(bytes, /*exclusive=*/true));
  table.LeaveCall(mark);
}


TEST(HostService, OneTaskPerCallAndTakeReleasesTheSlot) {
  HostServiceTest fixture;
  ASSERT_NE(fixture.page, 0u);
  fixture.Start(WindowOpKind::kBoundsGet, &fixture.token);
  // One call, one task on the UI thread.
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 1u);
  // The result is not there before the UI thread ran the operation.
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(fixture.page, fixture.token, &result),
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
  EXPECT_EQ(HostService::Get().TakeCall(fixture.page, fixture.token, &result),
            WEB0_PL_ERR_CLOSED);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
}

TEST(HostService, AZeroWakerFreesTheSlotOnCompletion) {
  HostServiceTest fixture;
  WindowOp op;
  op.kind = WindowOpKind::kShow;
  op.window_id = 5;
  uint64_t token = 0;
  EXPECT_EQ(HostService::Get().StartOp(fixture.page, std::move(op), nullptr,
                                       &token),
            WEB0_PL_OK);
  ASSERT_NE(token, 0u);
  fixture.ui.runner_->RunPendingTasks();
  // Nothing waits for a fire-and-forget call: the host freed the slot.
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  EXPECT_EQ(g_call_wakes, 0);
}

TEST(HostService, TheCloseOfAContextCancelsEveryCall) {
  HostServiceTest fixture;
  uint64_t first = 0;
  uint64_t second = 0;
  fixture.Start(WindowOpKind::kShow, &first);
  fixture.Start(WindowOpKind::kHide, &second);
  ASSERT_NE(first, second);
  EXPECT_EQ(HostService::Get().CallCount(), 2u);
  HostService::Get().UnregisterContext(fixture.page);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(fixture.page, first, &result),
            WEB0_PL_ERR_CLOSED);
  // The tasks of the UI thread are still there: they complete slots that are
  // gone, and touch nothing.
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  // The fixture unregisters a context that is gone already: a no-op.
}

TEST(HostService, ACancelLetsTheSlotGoAndTheLateResultIsDropped) {
  HostServiceTest fixture;
  fixture.Start(WindowOpKind::kBoundsGet, &fixture.token);
  HostService::Get().CancelCall(fixture.page, fixture.token);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  fixture.ui.runner_->RunPendingTasks();
  // The operation ran, and its result went nowhere.
  EXPECT_EQ(fixture.ui.ops, 1);
  EXPECT_EQ(g_call_wakes, 0);
}

TEST(HostService, TheCapabilitiesAreASnapshotWithNoTask) {
  HostServiceTest fixture;
  HostService::Get().PublishCapabilities(WEB0_PL_WINCAP_MOVE |
                                         WEB0_PL_WINCAP_SHOW_HIDE);
  EXPECT_EQ(HostService::Get().Capabilities(),
            WEB0_PL_WINCAP_MOVE | WEB0_PL_WINCAP_SHOW_HIDE);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, TheKeepAliveOfAContextLightsOnceAndGoesOutWithIt) {
  HostServiceTest fixture;
  EXPECT_FALSE(fixture.ui.keep_alive_any);
  EXPECT_EQ(fixture.ui.keep_alive_changes, 0);
  // One context, two demands: the app hears one edge.
  EXPECT_EQ(HostService::Get().KeepAliveAdd(fixture.page), WEB0_PL_OK);
  EXPECT_TRUE(fixture.ui.keep_alive_any);
  EXPECT_EQ(fixture.ui.keep_alive_changes, 1);
  EXPECT_EQ(HostService::Get().KeepAliveAdd(fixture.page), WEB0_PL_OK);
  EXPECT_TRUE(fixture.ui.keep_alive_any);
  EXPECT_EQ(fixture.ui.keep_alive_changes, 1);
  // One demand left: the app stays up.
  EXPECT_EQ(HostService::Get().KeepAliveRelease(fixture.page), WEB0_PL_OK);
  EXPECT_TRUE(fixture.ui.keep_alive_any);
  EXPECT_EQ(fixture.ui.keep_alive_changes, 1);
  // The last one: the app hears the way back, once.
  EXPECT_EQ(HostService::Get().KeepAliveRelease(fixture.page), WEB0_PL_OK);
  EXPECT_FALSE(fixture.ui.keep_alive_any);
  EXPECT_EQ(fixture.ui.keep_alive_changes, 2);
  // A release of no demand is a no-op, not an edge.
  EXPECT_EQ(HostService::Get().KeepAliveRelease(fixture.page), WEB0_PL_OK);
  EXPECT_FALSE(fixture.ui.keep_alive_any);
  EXPECT_EQ(fixture.ui.keep_alive_changes, 2);
}

TEST(HostService, TheCloseOfAContextGivesItsKeepAliveBack) {
  HostServiceTest fixture;
  const uint64_t page = fixture.page;
  EXPECT_EQ(HostService::Get().KeepAliveAdd(page), WEB0_PL_OK);
  EXPECT_EQ(HostService::Get().KeepAliveAdd(page), WEB0_PL_OK);
  EXPECT_TRUE(fixture.ui.keep_alive_any);
  HostService::Get().UnregisterContext(page);
  fixture.page = 0;
  // The context went with its demands: the app hears the way back once.
  EXPECT_FALSE(fixture.ui.keep_alive_any);
  EXPECT_EQ(fixture.ui.keep_alive_changes, 2);
  // A context the service does not hold names nothing to add or release.
  EXPECT_EQ(HostService::Get().KeepAliveAdd(page), WEB0_PL_ERR_CLOSED);
  EXPECT_EQ(HostService::Get().KeepAliveRelease(page), WEB0_PL_ERR_CLOSED);
  EXPECT_FALSE(fixture.ui.keep_alive_any);
  EXPECT_EQ(fixture.ui.keep_alive_changes, 2);
}

TEST(HostService, ASubscriptionDeliversEventsAndDropsOnce) {
  HostServiceTest fixture;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  EXPECT_EQ(HostService::Get().Subscribe(fixture.page, 5, WEB0_PL_EVENT_ALL, cb,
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
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 1u);
  fixture.page_runner->RunPendingTasks();
  // Stopping the subscription drops its data once, on the runner of the
  // context, after the callbacks that may be running.
  HostService::Get().Unsubscribe(fixture.page, subscription);
  EXPECT_EQ(g_sub_drops, 0);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_sub_drops, 1);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_RESIZED, state);
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 0u);
}

TEST(HostService, AShutdownWhileAPostIsUnderWayDropsOnceAndAnswersState) {
  BlockingHostUi ui;
  auto runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  HostServiceTest fixture(&ui);
  fixture.RegisterPage(0, "https://test", runner);
  const uint64_t id = fixture.page;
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
  auto runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  HostServiceTest fixture(&ui);
  fixture.RegisterPage(0, "https://test", runner);
  const uint64_t id = fixture.page;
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
}

TEST(HostService, AShutdownSendsAQueuedUiTaskBackToItsContext) {
  HostServiceTest fixture;
  g_ui_runs = 0;
  g_ui_drops = 0;
  CallFixture call;
  const web0_pl_ui_task_t task = UiTaskOf();
  uint64_t token = 0;
  ASSERT_EQ(HostService::Get().PostUiTask(fixture.page, task, &call.call, &token),
            WEB0_PL_OK);
  // The UI thread never ran the task; the shutdown sends the block back to
  // the sequence of its context, where the data of the plugin lives (1302).
  HostService::Get().SetUi(nullptr);
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 0);
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 1u);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 1);
  // The slot waits for the take, with the state of the shutdown.
  HostResult result;
  ASSERT_EQ(HostService::Get().TakeCall(fixture.page, token, &result),
            WEB0_PL_OK);
  EXPECT_EQ(result.status, WEB0_PL_ERR_STATE);
  EXPECT_EQ(g_call_wakes, 1);
}

TEST(HostService, ASubscriptionCheckAfterTheUiWentDropsOnce) {
  HostServiceTest fixture;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.page, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  // The check of the subscription is queued on the UI thread; the UI goes
  // before it runs. The check re-reads the UI side and refuses, and the data
  // of the subscription goes once.
  HostService::Get().SetUi(nullptr);
  EXPECT_EQ(g_sub_drops, 0);
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_sub_drops, 1);
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 0u);
}

TEST(HostService, ACloseEventAfterTheUiWentPostsNothing) {
  HostServiceTest fixture;
  g_close_prevent = false;
  g_delivered = 0;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.page, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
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
  ASSERT_EQ(fixture.page_runner->NumPendingTasks(), 1u);
  HostService::Get().SetUi(nullptr);
  EXPECT_TRUE(decided);
  EXPECT_FALSE(allowed);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
  fixture.page_runner->RunPendingTasks();
  // The delivery found no ask: no callback, and no report back to a UI that
  // is gone.
  EXPECT_EQ(g_delivered, 0);
  EXPECT_EQ(g_sub_drops, 1);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, AForeignContextCannotTakeACall) {
  HostServiceTest fixture;
  fixture.Start(WindowOpKind::kShow, &fixture.token);
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(fixture.page + 1, fixture.token, &result),
            WEB0_PL_ERR_ARG);
  EXPECT_EQ(HostService::Get().CallCount(), 1u);
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().TakeCall(fixture.page, fixture.token, &result),
            WEB0_PL_OK);
}

TEST(HostService, OneDrainTakesAHundredConcurrentOps) {
  HostServiceTest fixture;
  constexpr int kThreadCount = 4;
  constexpr int kPerThread = 25;
  // One waker for every call of the drain, made once: the count of the wakes
  // starts at zero here, and the threads only read it.
  CallFixture call_of_test;
  base::WaitableEvent start(base::WaitableEvent::ResetPolicy::MANUAL,
                            base::WaitableEvent::InitialState::NOT_SIGNALED);
  std::vector<std::vector<uint64_t>> token_li(kThreadCount);
  std::vector<std::thread> thread_li;
  thread_li.reserve(kThreadCount);
  for (int at = 0; at < kThreadCount; ++at) {
    thread_li.emplace_back([&start, &fixture, &call_of_test, &token_li, at] {
      start.Wait();
      for (int op_at = 0; op_at < kPerThread; ++op_at) {
        WindowOp op;
        op.kind = WindowOpKind::kShow;
        op.window_id = 5;
        uint64_t token = 0;
        // No assertion in the threads: a refused start leaves its token out,
        // and the counts after the join say so.
        if (HostService::Get().StartOp(fixture.page, std::move(op),
                                       &call_of_test.call,
                                       &token) == WEB0_PL_OK) {
          token_li[at].push_back(token);
        }
      }
    });
  }
  start.Signal();
  for (std::thread& thread : thread_li) {
    thread.join();
  }
  EXPECT_EQ(HostService::Get().CallCount(),
            static_cast<size_t>(kThreadCount * kPerThread));
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(fixture.ui.ops, kThreadCount * kPerThread);
  EXPECT_EQ(g_call_wakes, kThreadCount * kPerThread);
  std::vector<uint64_t> asked_li;
  asked_li.reserve(kThreadCount * kPerThread);
  for (const std::vector<uint64_t>& part : token_li) {
    asked_li.insert(asked_li.end(), part.begin(), part.end());
  }
  // One drain over the hundred tokens answers them all, whatever order the
  // flat table holds them in (2505).
  std::vector<HostService::ReadyCall> taken =
      HostService::Get().TakeReadyCalls(fixture.page, asked_li);
  ASSERT_EQ(taken.size(), asked_li.size());
  std::vector<uint64_t> taken_token_li;
  taken_token_li.reserve(taken.size());
  for (const HostService::ReadyCall& ready : taken) {
    EXPECT_EQ(ready.status, WEB0_PL_OK);
    EXPECT_EQ(ready.result.window_id, 5);
    EXPECT_EQ(ready.result.state.bounds.width, 800);
    taken_token_li.push_back(ready.token);
  }
  // The answer is a set: every token once, none missed, none twice.
  std::sort(taken_token_li.begin(), taken_token_li.end());
  std::sort(asked_li.begin(), asked_li.end());
  EXPECT_EQ(taken_token_li, asked_li);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
  // The slots are gone: a second drain answers closed for every token, and
  // the table stays empty.
  std::vector<HostService::ReadyCall> again =
      HostService::Get().TakeReadyCalls(fixture.page, asked_li);
  ASSERT_EQ(again.size(), asked_li.size());
  for (const HostService::ReadyCall& ready : again) {
    EXPECT_EQ(ready.status, WEB0_PL_ERR_CLOSED);
  }
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
}

TEST(HostService, AnOutOfRangeMaskIsRefused) {
  HostServiceTest fixture;
  HostEventCallback cb;
  cb.call = &CountEvent;
  uint64_t subscription = 7;
  EXPECT_EQ(HostService::Get().Subscribe(fixture.page, 5, 0, cb, &subscription),
            WEB0_PL_ERR_ARG);
  EXPECT_EQ(HostService::Get().Subscribe(fixture.page, 5, WEB0_PL_EVENT_ALL + 1,
                                        cb, &subscription),
            WEB0_PL_ERR_ARG);
  EXPECT_EQ(subscription, 7u);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
}

TEST(HostService, NoEventFollowsTheCloseOfAWindow) {
  HostServiceTest fixture;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.page, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostService::Get().WindowClosed(5, 1);
  // The closed event and the removal are two tasks of the runner.
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 2u);
  // An event of the window that closed adds nothing: the subscription is
  // closing from the same critical section that queued those two.
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 2u);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_sub_drops, 1);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
}

// One message of the channel of a test: the channel and the bytes, and no
// store (2002).
HostMessage MsgOf(std::string_view channel, std::vector<uint8_t> bytes) {
  HostMessage message;
  message.channel = std::string(channel);
  message.bytes = std::move(bytes);
  return message;
}

TEST(HostService, APageMessageFindsNoHostWithoutTheScript) {
  HostServiceTest fixture;
  // One page, no startup script: the message goes nowhere (1303).
  EXPECT_FALSE(HostService::Get().PostHostMessage(
      fixture.page, MsgOf("chan", {1, 2, 3})));
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, APageMessageNamesItsWindowOnTheRunnerOfTheScript) {
  HostServiceTest fx;
  fx.RegisterHost();
  // The message is taken, and waits for the resolve of the UI thread.
  EXPECT_TRUE(HostService::Get().PostHostMessage(
      fx.page, MsgOf("chan", {3, 1, 4})));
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
  HostServiceTest fx;
  fx.RegisterHost();
  std::vector<uint8_t> big(kHostMessageByteMax + 1, 1);
  EXPECT_FALSE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", big)));
  EXPECT_FALSE(HostService::Get().SendToPage(fx.host, 5, MsgOf("chan", big)));
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, APageMessageOfAFullChannelLosesTheNewest) {
  HostServiceTest fx;
  fx.RegisterHost();
  for (size_t at = 0; at < kHostMessageInFlightMax; ++at) {
    ASSERT_TRUE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {1})));
  }
  EXPECT_EQ(HostService::Get().MessageCount(), kHostMessageInFlightMax);
  // The channel is full: the newest ask goes, the older ones stay (1303).
  EXPECT_FALSE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {2})));
  EXPECT_EQ(HostService::Get().MessageCount(), kHostMessageInFlightMax);
  fx.ui.runner_->RunPendingTasks();
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, static_cast<int>(kHostMessageInFlightMax));
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  // The channel drains: the next ask is taken again.
  EXPECT_TRUE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {3})));
  EXPECT_EQ(HostService::Get().MessageCount(), 1u);
}

TEST(HostService, TheScriptSendsOneTaskToOneSendMessage) {
  HostServiceTest fx;
  fx.RegisterHost();
  EXPECT_TRUE(HostService::Get().SendToPage(fx.host, 5,
                                            MsgOf("chan", {9, 8, 7})));
  // One ask, one task of the UI thread, and one SendMessage of it (1303).
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 1u);
  EXPECT_EQ(fx.ui.sent, 0);
  fx.ui.runner_->RunPendingTasks();
  EXPECT_EQ(fx.ui.sent, 1);
  EXPECT_EQ(fx.ui.sent_window, 5);
  EXPECT_EQ(fx.ui.sent_channel, "chan");
  EXPECT_EQ(fx.ui.sent_bytes, std::vector<uint8_t>({9, 8, 7}));
  // A message that transfers nothing carries no store (2002).
  EXPECT_TRUE(fx.ui.sent_store_sizes.empty());
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, APageCannotSendToAPage) {
  HostServiceTest fx;
  fx.RegisterHost();
  EXPECT_FALSE(HostService::Get().SendToPage(fx.page, 5, MsgOf("chan", {})));
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 0u);
}

TEST(HostService, TheMessagesToThePagesHaveACapInFlight) {
  HostServiceTest fx;
  fx.RegisterHost();
  for (size_t at = 0; at < kHostMessageInFlightMax; ++at) {
    ASSERT_TRUE(HostService::Get().SendToPage(fx.host, 5, MsgOf("chan", {1})));
  }
  // The UI thread holds the cap of the channel: a script in a loop is
  // refused here instead of piling a message per turn (1303).
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), kHostMessageInFlightMax);
  EXPECT_EQ(HostService::Get().SendCount(), kHostMessageInFlightMax);
  EXPECT_FALSE(HostService::Get().SendToPage(fx.host, 5, MsgOf("chan", {2})));
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), kHostMessageInFlightMax);
  // Every task that ran counts itself out: the next message is taken again.
  fx.ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().SendCount(), 0u);
  EXPECT_EQ(fx.ui.sent, static_cast<int>(kHostMessageInFlightMax));
  EXPECT_TRUE(HostService::Get().SendToPage(fx.host, 5, MsgOf("chan", {3})));
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 1u);
  fx.ui.runner_->RunPendingTasks();
  EXPECT_EQ(fx.ui.sent, static_cast<int>(kHostMessageInFlightMax) + 1);
}

TEST(HostService, TheCloseOfTheHostTakesItsMessagesWithIt) {
  HostServiceTest fx;
  fx.RegisterHost();
  ASSERT_TRUE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {1})));
  HostService::Get().UnregisterContext(fx.host);
  // The message that waited went with the receiver, and no ask is taken
  // from now on (1303).
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_FALSE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {1})));
  EXPECT_FALSE(HostService::Get().SendToPage(fx.host, 5, MsgOf("chan", {})));
  // The sends of the context that closed went with it, and the count of the
  // channel is back to zero.
  EXPECT_EQ(HostService::Get().SendCount(), 0u);
  fx.ui.runner_->RunPendingTasks();
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 0);
  EXPECT_EQ(fx.ui.sent, 0);
}

TEST(HostService, TheCloseOfTheSenderTakesItsMessagesWithIt) {
  HostServiceTest fx;
  fx.RegisterHost();
  ASSERT_TRUE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {1})));
  HostService::Get().UnregisterContext(fx.page);
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  fx.ui.runner_->RunPendingTasks();
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 0);
}

TEST(HostService, APageMessageAfterTheHostWentIsRefusedUntilItIsBack) {
  HostServiceTest fx;
  fx.RegisterHost();
  fx.ui.runner_->RunPendingTasks();
  HostService::Get().UnregisterContext(fx.host);
  // The route went with the receiver: the ask fails closed, and nothing
  // waits anywhere (1303, 2505).
  EXPECT_FALSE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {2})));
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 0u);
  EXPECT_EQ(fx.host_runner->NumPendingTasks(), 0u);
  // A startup script that registers again takes the asks of the pages.
  fx.RegisterHost();
  ASSERT_TRUE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {3})));
  EXPECT_EQ(HostService::Get().MessageCount(), 1u);
  fx.ui.runner_->RunPendingTasks();
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 1);
  EXPECT_EQ(MsgChannel(), "chan");
}

TEST(HostService, AShutdownLeavesNoMessageBehind) {
  HostServiceTest fx;
  fx.RegisterHost();
  ASSERT_TRUE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {1})));
  ASSERT_TRUE(HostService::Get().SendToPage(fx.host, 5, MsgOf("chan", {2})));
  HostService::Get().SetUi(nullptr);
  // The messages that waited are gone, and no ask is taken from now on
  // (1303).
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_FALSE(HostService::Get().SendToPage(fx.host, 5, MsgOf("chan", {})));
  EXPECT_FALSE(HostService::Get().PostHostMessage(fx.page, MsgOf("chan", {})));
  // The shutdown gives the slot of every send back: no count trails behind
  // the client (1706).
  EXPECT_EQ(HostService::Get().SendCount(), 0u);
  fx.ui.runner_->RunPendingTasks();
  fx.host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 0);
  EXPECT_EQ(fx.ui.sent, 0);
}

TEST(HostService, AMessageTheScriptRefusesLeavesNoEntry) {
  auto host_runner = base::MakeRefCounted<OnceRefusingTaskRunner>();
  HostServiceTest fixture;
  fixture.RegisterHost(host_runner);
  const uint64_t page = fixture.page;
  g_msg_delivered = 0;
  MsgBytes().clear();
  ASSERT_TRUE(
      HostService::Get().PostHostMessage(page, MsgOf("chan", {1})));
  // The resolve takes the message out of the table and posts the delivery;
  // the sequence of the script refuses that post.
  host_runner->refuse = true;
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(HostService::Get().MessageCount(), 0u);
  EXPECT_EQ(host_runner->NumPendingTasks(), 0u);
  EXPECT_EQ(g_msg_delivered, 0);
  // The next message goes all the way.
  ASSERT_TRUE(
      HostService::Get().PostHostMessage(page, MsgOf("chan", {2})));
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(host_runner->NumPendingTasks(), 1u);
  host_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 1);
  EXPECT_EQ(MsgBytes(), std::vector<uint8_t>({2}));
  host_runner->RunPendingTasks();
}

TEST(HostService, ThePageOfTheTokenTakesTheSendOnItsOwnThread) {
  HostServiceTest fx;
  fx.RegisterHost();
  // The page the fixture registered speaks for the frame token (1, 2): the
  // send of the script goes to its sequence, and no resolve of the UI
  // thread is in between (2002).
  EXPECT_TRUE(HostService::Get().DeliverToPage(1, 2, MsgOf("chan", {4, 5})));
  EXPECT_EQ(fx.page_runner->NumPendingTasks(), 1u);
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 0u);
  EXPECT_EQ(g_msg_delivered, 0);
  fx.page_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 1);
  EXPECT_EQ(MsgChannel(), "chan");
  EXPECT_EQ(MsgBytes(), std::vector<uint8_t>({4, 5}));
  // A token of no page is a message that goes nowhere.
  EXPECT_FALSE(HostService::Get().DeliverToPage(9, 9, MsgOf("chan", {})));
  EXPECT_EQ(fx.page_runner->NumPendingTasks(), 0u);
}

TEST(HostService, AShutdownClearsTheIndexOfThePages) {
  HostServiceTest fx;
  // The page of the fixture speaks for the frame token (1, 2), and the index
  // of the registrations answers the send before the shutdown.
  EXPECT_TRUE(HostService::Get().DeliverToPage(1, 2, MsgOf("chan", {1})));
  EXPECT_EQ(fx.page_runner->NumPendingTasks(), 1u);
  fx.page_runner->RunPendingTasks();
  HostService::Get().SetUi(nullptr);
  // The cancel of the shutdown empties the index of the pages: the token of
  // a frame names no page from then on, and a send that races the shutdown
  // goes nowhere (2505).
  EXPECT_FALSE(HostService::Get().DeliverToPage(1, 2, MsgOf("chan", {2})));
  EXPECT_EQ(fx.page_runner->NumPendingTasks(), 0u);
  EXPECT_EQ(g_msg_delivered, 1);
}

TEST(HostService, OnlyThePageOfAKindTakesTheSendOfItsToken) {
  auto runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  HostServiceTest fx;
  fx.RegisterHost();
  // The host and the worker of the test carry the token (0, 0) as the page
  // of this test does: the kind is what tells them apart (2002).
  fx.RegisterPage(0, "https://test", runner);
  fx.RegisterWorker("https://test");
  EXPECT_TRUE(HostService::Get().DeliverToPage(0, 0, MsgOf("chan", {6})));
  EXPECT_EQ(runner->NumPendingTasks(), 1u);
  EXPECT_EQ(fx.host_runner->NumPendingTasks(), 0u);
  EXPECT_EQ(fx.worker_runner->NumPendingTasks(), 0u);
  runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 1);
  EXPECT_EQ(MsgBytes(), std::vector<uint8_t>({6}));
}

TEST(HostService, TheEarliestPageOfATokenTakesTheSend) {
  HostServiceTest fx;
  fx.RegisterHost();
  // The fixture page is the main frame of the token (1, 2). A same-origin
  // subframe speaks for the token of its top frame too, so the token names
  // two live contexts now, the main frame first (2002, 2505).
  auto subframe_runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  const auto subframe_of = [subframe_runner](uint64_t* out) {
    ContextRecord record;
    record.kind = CallerKind::kPage;
    record.token_hi = 1;
    record.token_lo = 2;
    record.sink.runner = subframe_runner;
    record.msg_deliver = &DeliverHostMessageProbe;
    *out = HostService::Get().RegisterContext(std::move(record));
  };
  uint64_t subframe = 0;
  subframe_of(&subframe);
  ASSERT_NE(subframe, 0u);
  EXPECT_NE(subframe, fx.page);
  // The send of the script goes to the main frame, the earliest
  // registration of the token.
  EXPECT_TRUE(HostService::Get().DeliverToPage(1, 2, MsgOf("chan", {1})));
  EXPECT_EQ(fx.page_runner->NumPendingTasks(), 1u);
  EXPECT_EQ(subframe_runner->NumPendingTasks(), 0u);
  fx.page_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 1);
  // The subframe goes: the main frame keeps the route.
  HostService::Get().UnregisterContext(subframe);
  EXPECT_TRUE(HostService::Get().DeliverToPage(1, 2, MsgOf("chan", {2})));
  EXPECT_EQ(fx.page_runner->NumPendingTasks(), 1u);
  EXPECT_EQ(subframe_runner->NumPendingTasks(), 0u);
  fx.page_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 2);
  // A subframe that navigated back registers again, behind the main frame,
  // and does not take the route over.
  subframe_of(&subframe);
  ASSERT_NE(subframe, 0u);
  EXPECT_TRUE(HostService::Get().DeliverToPage(1, 2, MsgOf("chan", {3})));
  EXPECT_EQ(fx.page_runner->NumPendingTasks(), 1u);
  EXPECT_EQ(subframe_runner->NumPendingTasks(), 0u);
  fx.page_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 3);
  // The main frame goes: the send names the registration that is left, as
  // the walk over the registrations answered before.
  HostService::Get().UnregisterContext(fx.page);
  fx.page = 0;
  EXPECT_TRUE(HostService::Get().DeliverToPage(1, 2, MsgOf("chan", {4})));
  EXPECT_EQ(subframe_runner->NumPendingTasks(), 1u);
  subframe_runner->RunPendingTasks();
  EXPECT_EQ(g_msg_delivered, 4);
  // Every context of the token is gone: the send names no page.
  HostService::Get().UnregisterContext(subframe);
  EXPECT_FALSE(HostService::Get().DeliverToPage(1, 2, MsgOf("chan", {5})));
  EXPECT_EQ(subframe_runner->NumPendingTasks(), 0u);
}

TEST(HostService, AnEventTheSequenceRefusesLeavesNoSlotWaiting) {
  auto runner = base::MakeRefCounted<OnceRefusingTaskRunner>();
  HostServiceTest fixture;
  fixture.RegisterPage(0, "https://test", runner);
  const uint64_t id = fixture.page;
  g_delivered = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                id, 5, 1u << WEB0_PL_EVENT_MOVED, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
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
}

TEST(HostService, AShortUiTaskIsRefusedBeforeItsFields) {
  HostServiceTest fixture;
  web0_pl_ui_task_t task = UiTaskOf();
  task.struct_size = sizeof(web0_pl_ui_task_t) - 1;
  CallFixture call;
  uint64_t token = 0;
  EXPECT_EQ(HostService::Get().PostUiTask(fixture.page, task, &call.call, &token),
            WEB0_PL_ERR_ABI);
  EXPECT_EQ(token, 0u);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 0u);
  // A full struct with no run or no drop is malformed, and the block stays
  // with the plugin.
  g_ui_drops = 0;
  task.struct_size = sizeof(task);
  task.run = nullptr;
  EXPECT_EQ(HostService::Get().PostUiTask(fixture.page, task, &call.call, &token),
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
  HostServiceTest fixture;
  g_sub_drops = 0;
  g_in_callback = false;
  g_dropped_in_callback = false;
  HostEventCallback cb;
  cb.call = &OffInCallback;
  cb.drop = &DropWatched;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.page, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  g_off_context = fixture.page;
  g_off_subscription = subscription;
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  ASSERT_EQ(fixture.page_runner->NumPendingTasks(), 1u);
  // The callback stops its own subscription: the drop follows it on the
  // runner, never inside it.
  fixture.page_runner->RunPendingTasks();
  EXPECT_FALSE(g_dropped_in_callback);
  EXPECT_EQ(g_sub_drops, 0);
  fixture.page_runner->RunPendingTasks();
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
  HostServiceTest fixture;
  fixture.ui.check = false;
  g_sub_drops = 0;
  HostEventCallback cb;
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.page, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  // The refusal answers the drop on the runner of the context, once.
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 1u);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_sub_drops, 1);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 0u);
}

TEST(HostService, TheCloseOfAWindowEmitsClosedThenDrops) {
  HostServiceTest fixture;
  g_sub_drops = 0;
  g_delivered = 0;
  g_last_kind = -1;
  g_drop_kind = -1;
  HostEventCallback cb;
  cb.call = &CountEvent;
  cb.drop = &CountSubDropAfterEvent;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(fixture.page, 5, WEB0_PL_EVENT_ALL, cb,
                                        &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostService::Get().WindowClosed(5, 2);
  // The closed event and the removal are two tasks of the runner, in order.
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 2u);
  fixture.page_runner->RunPendingTasks();
  // The callback heard the closed event once, and the drop ran after it, on
  // the kind of that event.
  EXPECT_EQ(g_delivered, 1);
  EXPECT_EQ(g_last_kind, WEB0_PL_EVENT_CLOSED);
  EXPECT_EQ(g_drop_kind, WEB0_PL_EVENT_CLOSED);
  EXPECT_EQ(g_sub_drops, 1);
  EXPECT_EQ(HostService::Get().SubscriptionCount(), 0u);
}

TEST(HostService, AUiTaskRunsAndDropsOnce) {
  HostServiceTest fixture;
  g_ui_runs = 0;
  g_ui_drops = 0;
  CallFixture call;
  const web0_pl_ui_task_t task = UiTaskOf();
  uint64_t token = 0;
  EXPECT_EQ(HostService::Get().PostUiTask(fixture.page, task, &call.call, &token),
            WEB0_PL_OK);
  EXPECT_EQ(fixture.ui.runner_->NumPendingTasks(), 1u);
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(g_ui_runs, 1);
  EXPECT_EQ(g_ui_drops, 1);
  HostResult result;
  EXPECT_EQ(HostService::Get().TakeCall(fixture.page, token, &result),
            WEB0_PL_OK);
  EXPECT_EQ(g_call_wakes, 1);
}

TEST(HostService, AUiTaskThatNeverRanFreesOnThisThread) {
  HostServiceTest fixture;
  g_ui_runs = 0;
  g_ui_drops = 0;
  CallFixture call;
  const web0_pl_ui_task_t task = UiTaskOf();
  uint64_t token = 0;
  ASSERT_EQ(HostService::Get().PostUiTask(fixture.page, task, &call.call, &token),
            WEB0_PL_OK);
  HostService::Get().CancelCall(fixture.page, token);
  // The cancel came before the UI thread ran the task: the block goes here.
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 1);
  // A task cancelled before it runs does nothing when its turn comes.
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_EQ(g_ui_runs, 0);
  EXPECT_EQ(g_ui_drops, 1);
}

TEST(HostService, AUiTaskTheHostRefusedStaysWithThePlugin) {
  HostServiceTest fixture;
  fixture.ui.refuse_post = true;
  g_ui_drops = 0;
  CallFixture call;
  const web0_pl_ui_task_t task = UiTaskOf();
  uint64_t token = 0;
  EXPECT_EQ(HostService::Get().PostUiTask(fixture.page, task, &call.call, &token),
            WEB0_PL_ERR_STATE);
  // The task is the one of the plugin still: the host dropped nothing.
  EXPECT_EQ(g_ui_drops, 0);
  EXPECT_EQ(HostService::Get().CallCount(), 0u);
}

TEST(HostService, AShortOrForeignStructIsRefusedAtTheBoundary) {
  HostServiceTest fixture;
  web0_pl_call_t call = {};
  call.abi_version = WEB0_PL_ABI_VERSION;
  call.struct_size = sizeof(call) - 1;
  EXPECT_FALSE(Exact(call));
  call.struct_size = sizeof(call);
  EXPECT_TRUE(Exact(call));
  call.abi_version += 1;
  EXPECT_FALSE(Exact(call));

  web0_pl_caller_t caller = {};
  caller.abi_version = WEB0_PL_ABI_VERSION;
  caller.struct_size = sizeof(caller) - 1;
  EXPECT_FALSE(Exact(caller));
  caller.struct_size = sizeof(caller);
  EXPECT_TRUE(Exact(caller));

  web0_pl_result_t result = {};
  result.abi_version = WEB0_PL_ABI_VERSION;
  result.struct_size = sizeof(result) - 1;
  EXPECT_FALSE(Exact(result));
  result.struct_size = sizeof(result);
  EXPECT_TRUE(Exact(result));
  result.abi_version += 0x1'0000;
  EXPECT_FALSE(Exact(result));

  // The one window op is a struct of this ABI too: another version or another
  // length is no ask of this side.
  web0_pl_window_op_t ask = {};
  ask.abi_version = WEB0_PL_ABI_VERSION;
  ask.struct_size = sizeof(ask);
  EXPECT_TRUE(Exact(ask));
  ask.struct_size = sizeof(ask) - 1;
  EXPECT_FALSE(Exact(ask));
  ask.struct_size = sizeof(ask);
  ask.abi_version += 0x1'0000;
  EXPECT_FALSE(Exact(ask));

  // The call itself refuses the short descriptor before it reads the waker.
  WindowOp op;
  op.kind = WindowOpKind::kShow;
  uint64_t token = 0;
  call.abi_version = WEB0_PL_ABI_VERSION;
  call.struct_size = sizeof(call) - 1;
  EXPECT_EQ(HostService::Get().StartOp(fixture.page, std::move(op), &call, &token),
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
  // The directories of the OS application (2006) are the script's own: the
  // call and the kinds it names are for the main script alone.
  EXPECT_EQ(ExportOf(*app, "dir")->caller, kCallerMain);
  EXPECT_EQ(ExportOf(*app, "dir")->CapBit(), 0u);
  for (const char* name : {"DATA", "CACHE", "CONFIG", "TEMP"}) {
    EXPECT_EQ(ExportOf(*app, name)->caller, kCallerMain) << name;
    EXPECT_EQ(ExportOf(*app, name)->CapBit(), 0u) << name;
  }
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
                     "keepAlive", "exit", "on", "off", "loadPlugin", "allow",
                     "dir", "DATA", "CACHE", "CONFIG", "TEMP"},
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
  // The directories of the OS application (2006) are the script's own: no
  // caller of a page or a worker sees the call or the kinds it names.
  for (const char* name : {"dir", "DATA", "CACHE", "CONFIG", "TEMP"}) {
    EXPECT_FALSE(HasExport(constants, name)) << name;
    EXPECT_FALSE(HasExport(CropBuiltin(*app, kCallerWorker, 0, platform), name))
        << name;
  }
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
  HostServiceTest fixture;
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
  HostServiceTest fixture;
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
  ASSERT_EQ(HostService::Get().StartOp(fixture.page, std::move(op), &call.call,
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
  HostServiceTest fixture;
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
  ASSERT_EQ(HostService::Get().Subscribe(fixture.page, 5, mask, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_READY, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_TITLE, state, "hello");
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_TITLE, state, "pet");
  // One task per kind, whatever the count of the events.
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 2u);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 2);
  HostService::Get().Unsubscribe(fixture.page, subscription);
  fixture.page_runner->RunPendingTasks();
  // The title of the last one is the one the deliver saw.
  EXPECT_EQ(g_last_kind, WEB0_PL_EVENT_TITLE);
  EXPECT_EQ(LastTitle(), u"pet");
  // An unresponsive event after the subscription went reaches nothing.
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_UNRESPONSIVE, state);
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 0u);
}

// 1605: a burst of moves while one task is in flight is one call of the
// callback, with the bounds of the last event.
TEST(HostService, TenThousandMovesAreOneDeliveryWithTheLastBounds) {
  HostServiceTest fixture;
  g_delivered = 0;
  g_last_kind = -1;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.page, 5, 1u << WEB0_PL_EVENT_MOVED, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  for (int at = 0; at < 10000; ++at) {
    state.bounds = HostRect{at, at, 100, 100};
    HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  }
  // One task of the channel, whatever the count of the events: the page was
  // idle, and the event that lands is the last one (1605).
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 1u);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 1);
  EXPECT_EQ(g_last_kind, WEB0_PL_EVENT_MOVED);
  EXPECT_EQ(LastBounds().x, 9999);
  EXPECT_EQ(LastBounds().width, 100);
  HostService::Get().Unsubscribe(fixture.page, subscription);
  fixture.page_runner->RunPendingTasks();
}

// 1605: focused and blurred are one channel of state: the callback hears the
// last state, and the one between never lands.
TEST(HostService, FocusAndBlurAreOneChannelOfState) {
  HostServiceTest fixture;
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
      HostService::Get().Subscribe(fixture.page, 5, mask, cb, &subscription),
      WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_FOCUSED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_BLURRED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_FOCUSED, state);
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 1u);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 1);
  // The window is focused: the state the last event names.
  EXPECT_EQ(g_last_kind, WEB0_PL_EVENT_FOCUSED);
  HostService::Get().Unsubscribe(fixture.page, subscription);
  fixture.page_runner->RunPendingTasks();
}

// 1605: the runtime has a cap of mergeable event deliveries; an event that
// finds it full drops the oldest mergeable slot, whose task runs and delivers
// nothing.
TEST(HostService, TheCapDropsTheOldestMergeableEvent) {
  HostServiceTest fixture;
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
  // and the last four of the title channel find the cap full, so the four
  // oldest slots of the run, the moved channel of the first subscriptions in
  // the order of the publish, go.
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_RESIZED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_FOCUSED, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_SHOWN, state);
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_TITLE, state, "t");
  // Every slot posted a task, the four tombstones included: the cap counts
  // the deliveries that wait, not the tasks.
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), kSubCount * kChannelCount);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(DeliveredRecords().size(), kEventDeliverMax);
  // The four that delivered nothing are the moved slots of the first four
  // subscriptions in the order of the publish: the oldest posts of the run.
  ASSERT_GE(DeliveredRecords().size(), kSubCount - 4);
  EXPECT_EQ(DeliveredRecords()[0].kind, WEB0_PL_EVENT_MOVED);
  EXPECT_EQ(DeliveredRecords()[0].x, 111);
  int moved = 0;
  for (const DeliveredRecord& record : DeliveredRecords()) {
    if (record.kind == WEB0_PL_EVENT_MOVED) {
      ++moved;
      EXPECT_EQ(record.x, 111);
    }
  }
  EXPECT_EQ(moved, static_cast<int>(kSubCount - 4));
}

// 1605: a slot the cap marked dropped is live again when its channel gets a
// new event, and the task that was queued delivers the new state.
TEST(HostService, ARevivedSlotDeliversTheNewState) {
  HostServiceTest fixture;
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
  const size_t tasks = fixture.page_runner->NumPendingTasks();
  ASSERT_EQ(tasks, kSubCount * 5);
  // A new state of the channel the cap dropped: the slot waits already, so
  // no task is added, and the task delivers the new state.
  state.bounds = HostRect{1234, 0, 0, 0};
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), tasks);
  DeliveredRecords().clear();
  fixture.page_runner->RunPendingTasks();
  ASSERT_EQ(DeliveredRecords().size(), kSubCount * 5);
  // The four tasks that were tombstones deliver now, with the state that
  // revived them, and they are the first of the queue.
  for (uint64_t at = 0; at < 4; ++at) {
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
  HostServiceTest fixture;
  g_delivered = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.page, 5, 1u << WEB0_PL_EVENT_READY, cb, &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  // Past the cap of the mergeable events: every one of these still has a
  // task of its own.
  constexpr int kCount = 4200;
  for (int at = 0; at < kCount; ++at) {
    HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_READY, state);
  }
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), static_cast<size_t>(kCount));
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, kCount);
  HostService::Get().Unsubscribe(fixture.page, subscription);
  fixture.page_runner->RunPendingTasks();
}

// 1605: a runtime whose deliveries are all sequential has nothing mergeable
// for the cap to drop: a mergeable event that arrives still goes.
TEST(HostService, AMergeableEventGoesPastACapOfSequentialOnes) {
  HostServiceTest fixture;
  g_delivered = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.page, 5,
                1u << WEB0_PL_EVENT_READY | 1u << WEB0_PL_EVENT_MOVED, cb,
                &subscription),
            WEB0_PL_OK);
  fixture.ui.runner_->RunPendingTasks();
  HostWindowState state;
  constexpr int kCount = 4200;
  for (int at = 0; at < kCount; ++at) {
    HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_READY, state);
  }
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), static_cast<size_t>(kCount));
  HostService::Get().WindowEvent(5, 1, WEB0_PL_EVENT_MOVED, state);
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(),
            static_cast<size_t>(kCount) + 1);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, kCount + 1);
  HostService::Get().Unsubscribe(fixture.page, subscription);
  fixture.page_runner->RunPendingTasks();
}

// The close ask of 1303: a window with no close subscriber closes at once,
// under the call.
TEST(HostService, ACloseAskWithoutSubscribersClosesAtOnce) {
  HostServiceTest fixture;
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
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 0u);
}

// The done of an ask that nobody can prevent is the caller's: it runs outside
// the lock of the service, where a callback that calls back into it cannot
// deadlock (1303).
TEST(HostService, ACloseAskWithoutSubscribersRunsItsDoneOutsideTheLock) {
  HostServiceTest fixture;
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
  HostServiceTest fixture;
  g_sub_drops = 0;
  g_delivered = 0;
  g_close_prevent = true;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.page, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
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
  fixture.page_runner->RunPendingTasks();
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
  HostService::Get().Unsubscribe(fixture.page, subscription);
  fixture.page_runner->RunPendingTasks();
}

// A close subscriber that lets the window go: the ask decides for the close
// once the last callback ran, and before the deadline.
TEST(HostService, ACloseSubscriberWithoutAPreventLetsTheWindowGo) {
  HostServiceTest fixture;
  g_close_prevent = false;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.page, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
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
  fixture.page_runner->RunPendingTasks();
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_TRUE(decided);
  EXPECT_TRUE(allowed);
  // The callback decided the ask; the deadline never ran.
  EXPECT_EQ(fixture.ui.delayed_li.size(), 1u);
  HostService::Get().Unsubscribe(fixture.page, subscription);
  fixture.page_runner->RunPendingTasks();
}

// A subscriber that never answers keeps the window no longer than the
// deadline of the ask.
TEST(HostService, ACloseAskTimesOutAndCloses) {
  HostServiceTest fixture;
  g_close_prevent = false;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.page, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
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
  HostService::Get().Unsubscribe(fixture.page, subscription);
  fixture.page_runner->RunPendingTasks();
}

// A UI that refuses the deadline of a close ask decides it at once, as if the
// deadline came first: no subscriber that answered so far prevented it
// (1303).
TEST(HostService, ACloseAskTheUiRefusesDecidesAtOnce) {
  HostServiceTest fixture;
  g_close_prevent = false;
  g_delivered = 0;
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(1);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  ASSERT_EQ(HostService::Get().Subscribe(
                fixture.page, 5, 1u << WEB0_PL_EVENT_CLOSE, cb, &subscription),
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
  EXPECT_EQ(fixture.page_runner->NumPendingTasks(), 1u);
  fixture.page_runner->RunPendingTasks();
  EXPECT_EQ(g_delivered, 0);
  fixture.ui.refuse_post = false;
  HostService::Get().Unsubscribe(fixture.page, subscription);
  fixture.page_runner->RunPendingTasks();
}

// The deliver of a close ask that prevents: the ask the event carried is
// marked, as the prevent of a page does.
TEST(HostService, ACloseAskCarriesItsRequest) {
  HostServiceTest fixture;
  g_close_prevent = true;
  const uint64_t id = fixture.page;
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
  fixture.page_runner->RunPendingTasks();
  fixture.ui.runner_->RunPendingTasks();
  EXPECT_TRUE(decided);
  EXPECT_FALSE(allowed);
  EXPECT_EQ(fixture.ui.delayed_li.size(), 1u);
  fixture.page_runner->RunPendingTasks();
}

}  // namespace

}  // namespace
}  // namespace web0
