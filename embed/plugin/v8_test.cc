// Copyright 2026 The web0 Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/path_service.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/test/test_simple_task_runner.h"
#include "base/threading/platform_thread.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/gurl.h"
#include "url/origin.h"
#include "url/url_util.h"
#include "v8/include/libplatform/libplatform.h"
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-initialization.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-persistent-handle.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"
#include "v8/include/v8-script.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/test_policy.h"

// The plugin SDK of `web0:demo` on a real isolate (0310). One process, one
// V8; every test gets a context of its own, and the demo plugin loads once,
// before the first context of the suite exists.

namespace web0 {
namespace {

// The file of the demo plugin: what `WEB0_PLUGIN_DEMO` names, or what the
// build laid beside the executable. Empty where neither is there, and the
// tests skip instead of faking a plugin (0310 二.4).
base::FilePath DemoPath() {
  std::unique_ptr<base::Environment> environment(base::Environment::Create());
  std::optional<std::string> written =
      environment->GetVar("WEB0_PLUGIN_DEMO");
  if (written && !written->empty()) {
    return base::FilePath::FromUTF8Unsafe(*written);
  }
  base::FilePath exe_dir;
  if (!base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    return base::FilePath();
  }
  return exe_dir.Append(FILE_PATH_LITERAL("plugin"))
      .Append(FILE_PATH_LITERAL("demo"))
      .Append(FILE_PATH_LITERAL("libweb0_demo.dylib"));
}

// One bench of a test: the isolate entered, a context of `app://localhost`
// with `__web0Bind` installed, and the runner of the context. The members
// unwind in the reverse of this order, which is the order the calls of the
// teardown need: the release of the context runs in the destructor body,
// while the isolate lives (0310 二.8); the scopes go after it.
struct Bench {
  v8::Isolate* const isolate;
  v8::Isolate::Scope isolate_scope;
  v8::HandleScope handle_scope;
  v8::Local<v8::Context> context;
  v8::Context::Scope context_scope;
  scoped_refptr<base::TestSimpleTaskRunner> runner;
  std::unique_ptr<PluginContext> plugin;

  explicit Bench(v8::Isolate* in_isolate)
      : isolate(in_isolate),
        isolate_scope(in_isolate),
        handle_scope(in_isolate),
        context(v8::Context::New(in_isolate)),
        context_scope(context),
        runner(base::MakeRefCounted<base::TestSimpleTaskRunner>()) {
    // The tests use no UI thread and no window: every call of a builtin is
    // refused above the service, and nothing posts to a window (0310 二.8).
    HostService::Get().SetUi(nullptr);
    plugin = std::make_unique<PluginContext>(
        isolate, context, url::Origin::Create(GURL("app://localhost/")),
        runner, CallerKind::kPage, 0, 0);
    CHECK(plugin->Install()) << "no __web0Bind on the context of the test";
    // A page reads the plugin from the module `web0:demo`, whose source the
    // loader writes around `__web0Bind`. The tests bind here once and read
    // the object as `demo`.
    CHECK(Run("globalThis.demo = __web0Bind('demo')")->IsObject())
        << "no object of the demo plugin on the context of the test";
  }

  Bench(const Bench&) = delete;
  Bench& operator=(const Bench&) = delete;

  ~Bench() {
    // The release runs while the isolate is entered: the scopes are members
    // that unwind after this body.
    plugin->Release();
  }

  // Compiles and runs `source` in the context, and answers the value. A
  // compile or a run that failed is a failure of the test, and the answer is
  // `undefined` so the caller's own assertion decides.
  v8::Local<v8::Value> Run(std::string_view source) {
    // A run is a block of its own: a name one run declares at the top is free
    // for the next one in the one context of the bench, and the value of the
    // block is the one of its last expression.
    const std::string block = "{" + std::string(source) + "}";
    v8::Local<v8::String> text;
    if (!v8::String::NewFromUtf8(isolate, block.data(),
                                 v8::NewStringType::kNormal,
                                 static_cast<int>(block.size()))
             .ToLocal(&text)) {
      ADD_FAILURE() << "no string: " << source;
      return v8::Undefined(isolate);
    }
    v8::Local<v8::Script> script;
    if (!v8::Script::Compile(context, text).ToLocal(&script)) {
      ADD_FAILURE() << "no compile: " << source;
      return v8::Undefined(isolate);
    }
    v8::Local<v8::Value> value;
    if (!script->Run(context).ToLocal(&value)) {
      ADD_FAILURE() << "no run: " << source;
      return v8::Undefined(isolate);
    }
    return value;
  }

  // True where `source` answers true.
  bool RunIsTrue(std::string_view source) {
    return Run(source)->IsTrue();
  }

  // The number `source` answers with, as a word.
  int64_t RunInt(std::string_view source) {
    int64_t out = 0;
    if (!Run(source)->IntegerValue(context).To(&out)) {
      ADD_FAILURE() << "no number: " << source;
    }
    return out;
  }

  // The text `source` answers with, as UTF-8.
  std::string RunText(std::string_view source) {
    v8::String::Utf8Value text(isolate, Run(source));
    return std::string(*text ? *text : "", text.length());
  }

  // Runs the tasks of the context until the promise left the pending state,
  // with a bound of wall time for the work the plugin gave the pool of the
  // process. A promise that never settles is a failure.
  void PumpToSettle(v8::Local<v8::Promise> promise) {
    const base::TimeTicks deadline = base::TimeTicks::Now() + base::Seconds(10);
    while (promise->State() == v8::Promise::kPending) {
      if (runner->HasPendingTask()) {
        runner->RunPendingTasks();
      } else if (base::TimeTicks::Now() > deadline) {
        ADD_FAILURE() << "the promise never settled";
        return;
      } else {
        base::PlatformThread::Sleep(base::Milliseconds(1));
      }
    }
  }
};

class Web0PluginV8Test : public testing::Test {
 public:
  static void SetUpTestSuite() {
    if (platform_) {
      return;
    }
    // `app://localhost` is the origin of the tests, and an origin at all only
    // where `app` is a standard scheme: the client lists it in its content
    // client, and the test lists it here, before anything locks the lists.
    url::AddStandardScheme(
        "app", url::SCHEME_WITH_HOST_PORT_AND_USER_INFORMATION);
    // The work of the plugin (`later`, the call of a channel) posts to the
    // pool of the process, which a bare test binary does not start. One pool
    // for the suite; the launcher's own, where there is one, is left alone.
    if (!base::ThreadPoolInstance::Get()) {
      base::ThreadPoolInstance::Create("web0_plugin_v8_test");
      base::ThreadPoolInstance::Get()->Start({3});
    }
    // The finalizer tests force a collection, which asks for --expose-gc.
    v8::V8::SetFlagsFromString("--expose-gc");
    platform_ = v8::platform::NewDefaultPlatform().release();
    v8::V8::InitializePlatform(platform_);
    // The snapshot sits beside the executable. The entry of a directory takes
    // what it is given for the path of an executable and cuts the last name
    // off it, so the file is named in full.
    base::FilePath snapshot;
    EXPECT_TRUE(base::PathService::Get(base::DIR_EXE, &snapshot));
    snapshot = snapshot.Append(FILE_PATH_LITERAL("snapshot_blob.bin"));
    v8::V8::InitializeExternalStartupDataFromFile(snapshot.value().c_str());
    CHECK(v8::V8::Initialize());
    v8::Isolate::CreateParams params;
    params.array_buffer_allocator =
        v8::ArrayBuffer::Allocator::NewDefaultAllocator();
    // The handles of the plugin make objects of V8, which takes a heap of
    // cppgc (0304): no cpp heap, no resource wrapper (0310 二.3).
    std::unique_ptr<v8::CppHeap> cpp_heap =
        v8::CppHeap::Create(platform_, v8::CppHeapCreateParams({}));
    params.cpp_heap = cpp_heap.get();
    isolate_ = v8::Isolate::New(params);
    static_cast<void>(cpp_heap.release());  // The isolate owns the heap now.
    // The demo plugin loads before any PluginContext exists (0302).
    const base::FilePath path = DemoPath();
    have_demo_ = !path.empty() && base::PathExists(path);
    if (have_demo_) {
      PluginHost::Get().Load({path.value()}, base::FilePath());
      have_demo_ = PluginHost::Get().Find("demo") != nullptr;
    }
  }

  static void TearDownTestSuite() {
    if (!platform_) {
      return;
    }
    isolate_->Dispose();
    isolate_ = nullptr;
    v8::V8::Dispose();
    v8::V8::DisposePlatform();
    delete platform_;
    platform_ = nullptr;
  }

  static v8::Isolate* test_isolate() { return isolate_; }
  static bool have_demo() { return have_demo_; }

 protected:
  void SetUp() override {
    if (!have_demo_) {
      GTEST_SKIP()
          << "no demo plugin at " << DemoPath()
          << "; build it with: bun script/pluginBuild.js "
             "--manifest-path crate/dev/plugin_example --out "
             "engine/out/<build_key>/plugin/demo";
    }
  }

  static v8::Platform* platform_;
  static v8::Isolate* isolate_;
  static bool have_demo_;
};

v8::Platform* Web0PluginV8Test::platform_ = nullptr;
v8::Isolate* Web0PluginV8Test::isolate_ = nullptr;
bool Web0PluginV8Test::have_demo_ = false;

TEST_F(Web0PluginV8Test, SyncShapes) {
  Bench bench(test_isolate());
  EXPECT_EQ(5, bench.RunInt("demo.add(2, 3)"));
  // The tuple crosses as an array of two, and answers as one (0309).
  EXPECT_TRUE(bench.RunIsTrue(
      "const [a, b] = demo.swap([1, 2]); a === 2 && b === 1"));
  // The struct crosses as `{ x, y }`, there and back.
  EXPECT_TRUE(bench.RunIsTrue(
      "const p = demo.midpoint({x: 0, y: 0}, {x: 2, y: 4});"
      " p.x === 1 && p.y === 2"));
  // The `Result::Err` of the plugin is an `Error` of the page, with the
  // message the plugin gave (0303).
  EXPECT_EQ("Error|the example fails",
            bench.RunText(
                "let name = '', message = '';"
                "try { demo.fail(); } catch (e) { name = e.name;"
                " message = e.message; }"
                "name + '|' + message"));
  // A panic of an unwind build is an `Error` of the page (0303). The build
  // of `pluginBuild.js` unwinds; an abort build crashes at the entry, which
  // this test cannot skip.
  EXPECT_EQ("the plugin panicked",
            bench.RunText(
                "let message = '';"
                "try { demo.boom(); } catch (e) { message = e.message; }"
                "message"));
}

// The number `value` answers with, as a word. A value of no number is a
// failure of the caller's test.
int64_t LocalInt(v8::Isolate* isolate,
                 v8::Local<v8::Context> context,
                 v8::Local<v8::Value> value) {
  int64_t out = 0;
  if (!value->IntegerValue(context).To(&out)) {
    ADD_FAILURE() << "the value answers no number";
  }
  return out;
}

// The text `value` answers with, as UTF-8; the message alone for an `Error`,
// whose text names its kind first.
std::string LocalText(v8::Isolate* isolate, v8::Local<v8::Value> value) {
  if (value->IsNativeError()) {
    v8::Local<v8::Value> message;
    if (value.As<v8::Object>()
            ->Get(isolate->GetCurrentContext(),
                  v8::String::NewFromUtf8Literal(isolate, "message")
                      .As<v8::Value>())
            .ToLocal(&message)) {
      value = message;
    }
  }
  v8::String::Utf8Value text(isolate, value);
  return std::string(*text ? *text : "", text.length());
}

TEST_F(Web0PluginV8Test, AsyncLater) {
  Bench bench(test_isolate());
  // The future of the plugin is a promise of the page, pending while the
  // work of the plugin runs on the pool (0306). The promise read below is the
  // one of the plugin, not the one of its `then`, which answers with what the
  // callback returns.
  v8::Local<v8::Promise> promise =
      bench.Run("globalThis.done = false;"
                " globalThis.later = demo.later(5);"
                " later.then(() => { globalThis.done = true; });"
                " later")
          .As<v8::Promise>();
  ASSERT_EQ(v8::Promise::kPending, promise->State());
  bench.PumpToSettle(promise);
  ASSERT_EQ(v8::Promise::kFulfilled, promise->State());
  EXPECT_EQ(5, LocalInt(test_isolate(), bench.context, promise->Result()));
  // The microtasks of the settle ran with the poll (0306): the `then` above
  // is done by the time the pump came back.
  EXPECT_TRUE(bench.RunIsTrue("done"));
}

TEST_F(Web0PluginV8Test, ResourceShapes) {
  Bench bench(test_isolate());
  // A wrapper of a resource reads as an object with no constructor: the type
  // is opaque, and `new T()` is not a thing of the page (0308).
  EXPECT_TRUE(
      bench.RunIsTrue("const c = demo.make(); c.constructor === undefined"));
  // The pure functions of the module and the methods of the prototype share
  // one state of the plugin (0308).
  EXPECT_TRUE(bench.RunIsTrue(
      "const c = demo.make();"
      " demo.count(c) === 0 && demo.bump(c, 2) === 2 && demo.count(c) === 2"
      " && c.bump(3) === 5 && c.count() === 5 && demo.count(c) === 5"));
  // `close` takes the value back, and the wrapper the page holds closes with
  // it: the method side refuses with the same text as the function side. The
  // SDK names the function and the argument an error of a resource came by.
  EXPECT_EQ("7|count: the argument \"self\" the resource is closed",
            bench.RunText("const c = demo.make(); demo.bump(c, 7);"
                          " const n = demo.close(c);"
                          " let text = '';"
                          " try { c.count(); } catch (e) { text = e.message; }"
                          " n + '|' + text"));
  EXPECT_EQ("count: the argument \"counter\" the resource is closed",
            bench.RunText("const c = demo.make(); demo.close(c);"
                          " let text = '';"
                          " try { demo.count(c); } catch (e) { text = e.message; }"
                          " text"));
}

TEST_F(Web0PluginV8Test, BorrowReentry) {
  Bench bench(test_isolate());
  // The call holds `counter` for mutation while it runs: the function of the
  // page may reenter the plugin, and the second exclusive borrow of the same
  // value refuses instead of aliasing it (0304). The refusal is the exception
  // of the inner call, and it reaches the page as it is.
  EXPECT_EQ("bump: the argument \"counter\" the resource is borrowed",
            bench.RunText("globalThis.c = demo.make();"
                          " let text = '';"
                          " try { demo.reenter(c, () => demo.bump(c, 1)); }"
                          " catch (e) { text = e.message; }"
                          " text"));
  // The write of the outer call happened, and its borrow went with it: the
  // value borrows again after the call.
  EXPECT_EQ(1, bench.RunInt("demo.count(c)"));
}

TEST_F(Web0PluginV8Test, ChannelRoundTrip) {
  Bench bench(test_isolate());
  // The plugin keeps the function of the page over the channel of its
  // context (0308).
  ASSERT_GE(bench.RunInt(
                "globalThis.answer = -1;"
                " demo.listen((n) => { globalThis.answer = n * 2;"
                "   demo.mark_thread(); return n + 1; })"),
            1);
  // `call_async` posts the call from the entry to the sequence of the
  // context: the callback runs there, and the poll of the wake settles the
  // promise.
  v8::Local<v8::Promise> promise = bench.Run("demo.ping(3)").As<v8::Promise>();
  bench.PumpToSettle(promise);
  ASSERT_EQ(v8::Promise::kFulfilled, promise->State());
  EXPECT_EQ(5, LocalInt(test_isolate(), bench.context, promise->Result()));
  EXPECT_EQ(6, bench.RunInt("answer"));
  // The callback marked its thread, and the entries of the plugin ran there
  // too: the whole round trip stayed on the thread of the isolate (0310 二.6).
  EXPECT_TRUE(bench.RunIsTrue("demo.last_thread_matches()"));
  // A call posted before the channel closes drops its descriptor exactly
  // once, in place of the run (0308): the queue drains with no second run of
  // the function of the page, and no second drop of the block.
  EXPECT_TRUE(bench.Run("demo.emit_now(21)")->IsUndefined());
  EXPECT_EQ(1, bench.RunInt("demo.forget_channel()"));
  bench.runner->RunPendingTasks();
  EXPECT_EQ(6, bench.RunInt("answer"));
}

TEST_F(Web0PluginV8Test, ChannelClosedAfterContextClose) {
  // The context of the first bench closes with its channel; the static of
  // the plugin keeps the id, and the post of the next context reads it as
  // `Closed` (0308).
  {
    Bench bench(test_isolate());
    bench.Run("demo.listen(() => 0)");
  }
  Bench bench(test_isolate());
  v8::Local<v8::Promise> promise = bench.Run("demo.ping(3)").As<v8::Promise>();
  bench.PumpToSettle(promise);
  ASSERT_EQ(v8::Promise::kRejected, promise->State());
  EXPECT_EQ("the channel is closed",
            LocalText(test_isolate(), promise->Result()));
}

TEST_F(Web0PluginV8Test, CallsFailAfterClose) {
  v8::Global<v8::Function> add;
  {
    Bench bench(test_isolate());
    add.Reset(test_isolate(), bench.Run("demo.add").As<v8::Function>());
    // The release runs here, with the isolate alive (0310 二.8).
    bench.plugin->Release();
  }
  // The function outlives its context: a call of it in a context without a
  // PluginContext is refused with an Error, and the process does not crash.
  v8::Isolate::Scope isolate_scope(test_isolate());
  v8::HandleScope handle_scope(test_isolate());
  v8::Local<v8::Context> context = v8::Context::New(test_isolate());
  v8::Context::Scope context_scope(context);
  v8::Local<v8::Value> arg_li[2] = {v8::Integer::New(test_isolate(), 2),
                                    v8::Integer::New(test_isolate(), 3)};
  v8::TryCatch try_catch(test_isolate());
  v8::Local<v8::Value> answer;
  const bool called = add.Get(test_isolate())
                          ->Call(context, context->Global(), 2, arg_li)
                          .ToLocal(&answer);
  EXPECT_FALSE(called);
  ASSERT_TRUE(try_catch.HasCaught());
  EXPECT_EQ("the plugin context is gone",
            LocalText(test_isolate(), try_catch.Exception()));
  try_catch.Reset();
}

TEST_F(Web0PluginV8Test, GcDropsWrappers) {
  Bench bench(test_isolate());
  // The wrappers of the tests before this one are collected here, so the
  // count below names the drops of this test alone.
  isolate_->RequestGarbageCollectionForTesting(
      v8::Isolate::kFullGarbageCollection);
  isolate_->RequestGarbageCollectionForTesting(
      v8::Isolate::kFullGarbageCollection);
  // A hundred wrappers the page holds no more: the weak callback of each
  // drops the value of the plugin (0304).
  const int64_t drops_before = bench.RunInt("demo.counter_drops()");
  bench.Run("for (let i = 0; i < 100; ++i) { demo.bump(demo.make(), 2); }");
  isolate_->RequestGarbageCollectionForTesting(
      v8::Isolate::kFullGarbageCollection);
  // The second pass of the weak callbacks runs within the collection; the
  // second collection only covers a collector that defers them.
  isolate_->RequestGarbageCollectionForTesting(
      v8::Isolate::kFullGarbageCollection);
  EXPECT_EQ(drops_before + 100, bench.RunInt("demo.counter_drops()"));
  // The bytes the wrappers reported left the accounting of the isolate with
  // them (0304).
  EXPECT_EQ(0, v8::ExternalMemoryAccounter::
                   GetTotalAmountOfExternalAllocatedMemoryForTesting(
                       isolate_));
}

TEST_F(Web0PluginV8Test, ThousandInstances) {
  Bench bench(test_isolate());
  // The small loop of the card; the bench of 0312 takes the large one.
  EXPECT_EQ(1000, bench.RunInt(
                      "let sum = 0;"
                      " for (let i = 0; i < 1000; ++i)"
                      " { sum += demo.bump(demo.make(), 1); }"
                      " sum"));
}

TEST_F(Web0PluginV8Test, FastEntryHit) {
  Bench bench(test_isolate());
  // Natural JIT: a warm loop of ten thousand calls, no natives syntax. The
  // optimized call sites take the fast entry of 0307, the calls before the
  // optimization the slow one.
  EXPECT_EQ(0, bench.RunInt("demo.reset_calls(); demo.fast_calls()"));
  EXPECT_EQ(49995000, bench.RunInt(
                          "let s = 0;"
                          " for (let i = 0; i < 10000; ++i)"
                          " { s += demo.heat(i, 0); }"
                          " s"));
  // Every call crossed exactly one entry: a call of the fast entry never
  // re-runs over the slow one (the Turboshaft reducer propagates the
  // exception without a fallback, 0307), so the two counts sum to all the
  // calls. The hit of TurboFan is `fast > 0`, and the loop of this size is
  // expected to be fully optimized, where `slow` is 0: V8 reaches the
  // C function only over the fast entry, so zero slow calls is the direct
  // evidence, better than a comparison of times. Where an entry of this V8
  // still runs the slow path of an unoptimized frame, the sum and the
  // lopsidedness below still hold.
  EXPECT_GT(bench.RunInt("demo.fast_calls()"), 0);
  EXPECT_EQ(10000,
            bench.RunInt("demo.fast_calls() + demo.slow_calls()"));
  EXPECT_LT(bench.RunInt("demo.slow_calls()"),
            bench.RunInt("demo.fast_calls()"));
  // The wide scalar crosses as a BigInt, on the fast entry of the asserted
  // `heat2` (0307). Past the safe integer, both entries answer a BigInt, so
  // the strict equality holds either way the call site sits.
  EXPECT_TRUE(bench.RunIsTrue(
      "demo.heat2(1152921504606846976n) === 1152921504606846976n"));
  // The slow control: a function that answers a `String` has no fast entry,
  // and every one of ten thousand calls lands on the slow one.
  EXPECT_EQ(10000, bench.RunInt(
                       "demo.reset_calls();"
                       " for (let i = 0; i < 10000; ++i)"
                       " { demo.heat_slow(i); }"
                       " demo.slow_calls()"));
  // The side effect of a `Result` path runs once at an optimized call site:
  // the fast entry throws on the `Err`, and no slow call repeats it (0307).
  v8::Local<v8::Value> outcome = bench.Run(
      "function drive() {"
      "  for (let i = 0; i < 20000; ++i)"
      "   { try { demo.fail_at(i); } catch (e) {} }"
      "  demo.reset_calls();"
      "  let message = '';"
      "  try { demo.fail_at(7); } catch (e) { message = e.message; }"
      "  return [demo.fail_calls(), message];"
      "}"
      "drive()");
  ASSERT_TRUE(outcome->IsArray());
  v8::Local<v8::Array> pair = outcome.As<v8::Array>();
  v8::Local<v8::Value> count;
  v8::Local<v8::Value> message;
  ASSERT_TRUE(pair->Get(bench.context, 0).ToLocal(&count));
  ASSERT_TRUE(pair->Get(bench.context, 1).ToLocal(&message));
  int64_t fail_calls = 0;
  ASSERT_TRUE(count->IntegerValue(bench.context).To(&fail_calls));
  EXPECT_EQ(1, fail_calls);
  EXPECT_EQ("the example fails at 7",
            LocalText(test_isolate(), message));
}

TEST_F(Web0PluginV8Test, EntriesRunOnIsolateThread) {
  Bench bench(test_isolate());
  // The entries of a sync function, of a method and of a channel
  // registration all ran on the thread that marked itself (0310 二.6).
  EXPECT_TRUE(bench.RunIsTrue(
      "demo.mark_thread();"
      " demo.add(1, 2);"
      " const c = demo.make(); c.bump(1);"
      " demo.listen(() => 0);"
      " demo.last_thread_matches()"));
}

}  // namespace
}  // namespace web0
