// Copyright 2026 The web0 Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
#include "v8/include/v8-container.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-exception.h"
#include "v8/include/v8-function.h"
#include "v8/include/v8-isolate.h"
#include "v8/include/v8-microtask-queue.h"
#include "v8/include/v8-object.h"
#include "v8/include/v8-persistent-handle.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"
#include "v8/include/v8-script.h"
#include "web0/client/plugin_platform.h"
#include "web0/client/test/v8_env.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/grant_table.h"
#include "web0/plugin/plugin_context.h"
#include "web0/plugin/plugin_host.h"
#include "web0/plugin/test_support.h"
#include "web0/plugin/v8_util.h"
#include "web0/plugin/window_options.h"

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

// The platform of the test (1704): `app://localhost` is the trusted origin
// and may import every loaded plugin. The client answers stand in as the
// strings a page of the client reads.
class TestPlatform final : public PluginPlatform {
 public:
  bool IsTrustedOrigin(std::string_view origin) const override {
    return origin == "app://localhost";
  }
  bool IsModuleAllowed(std::string_view origin,
                       std::string_view /* module */) const override {
    return origin == "app://localhost";
  }
  uint32_t AllCap() const override { return web0::AllCap(); }
  uint32_t AppPageCap() const override { return web0::AppPageCap(); }
  std::vector<std::string> ArgLi() const override { return {}; }
  std::string Name() const override { return "web0_v8_test"; }
  std::string AppDir() const override { return {}; }
  std::string ExeDir() const override { return {}; }
  std::string Version() const override { return "0"; }
};

const TestPlatform kTestPlatform;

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

  explicit Bench(v8::Isolate* in_isolate, CallerKind kind = CallerKind::kPage)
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
        runner, kind, 0, 0);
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
    if (env_) {
      return;
    }
    // The plugin layer reads the client through `Platform()`: the test puts
    // its own answers in the place of the client's (1704).
    SetPlatformForTest(&kTestPlatform);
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
    // The finalizer tests force a collection, which asks for --expose-gc,
    // and the handles of the plugin make objects of V8, whose heap cppgc
    // provides (0304, 1709).
    V8Env::Options options;
    options.expose_gc = true;
    options.create_isolate = true;
    env_ = new V8Env(options);
    isolate_ = env_->isolate();
    // The demo plugin loads before any PluginContext exists (0302).
    const base::FilePath path = DemoPath();
    have_demo_ = !path.empty() && base::PathExists(path);
    if (have_demo_) {
      PluginHost::Get().Load({path.value()}, base::FilePath());
      have_demo_ = PluginHost::Get().Find("demo") != nullptr;
    }
  }

  static void TearDownTestSuite() {
    delete env_;
    env_ = nullptr;
    isolate_ = nullptr;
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

  static V8Env* env_;
  static v8::Isolate* isolate_;
  static bool have_demo_;
};

V8Env* Web0PluginV8Test::env_ = nullptr;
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

TEST_F(Web0PluginV8Test, HostContextBindsTheModuleOfAPlugin) {
  const int contexts_before = PluginHost::ContextCount();
  int64_t drops_before = 0;
  {
    // The context of the startup script (1609): its caller kind is the host,
    // and the plugin module binds to it as it does to a page. It does not
    // freeze the plugin table: `loadPlugin` grows the table until a module
    // binds, and the runtime creates this context at Start (1703).
    Bench bench(test_isolate(), CallerKind::kHost);
    EXPECT_EQ(contexts_before, PluginHost::ContextCount());
    EXPECT_TRUE(bench.RunIsTrue(
        "typeof demo.add === 'function' && typeof demo.make === 'function'"
        " && typeof demo.ping === 'function' && demo.__web0_m === undefined"));
    EXPECT_EQ(5, bench.RunInt("demo.add(2, 3)"));
    drops_before = bench.RunInt("demo.counter_drops()");
    // A resource the script keeps goes with the context, as a page's does.
    EXPECT_TRUE(bench.RunIsTrue("globalThis.held = demo.make(); true"));
    // The release of the context is what the stop of the runtime does: the
    // caller of the service goes, and the resource drops once.
    bench.plugin->Release();
    EXPECT_EQ(0u, bench.plugin->host_id());
    EXPECT_EQ(contexts_before, PluginHost::ContextCount());
  }
  EXPECT_EQ(contexts_before, PluginHost::ContextCount());
  {
    Bench bench(test_isolate());
    EXPECT_EQ(drops_before + 1, bench.RunInt("demo.counter_drops()"));
  }
}

TEST_F(Web0PluginV8Test, TheHostBindsTheWindowModule) {
  Bench bench(test_isolate(), CallerKind::kHost);
  const BuiltinModule* window = FindBuiltin("window");
  ASSERT_NE(window, nullptr);
  // One crop per context and module: the bind, the synthetic module and the
  // source read the same list (1703).
  const std::vector<const BuiltinExport*>* first =
      &bench.plugin->ExportsOf(*window);
  EXPECT_EQ(first, &bench.plugin->ExportsOf(*window));
  // The object of the bind answers every name of that list, the other half of
  // the host channel next to the page calls, and no `self`: the script has no
  // window of its own (1303).
  EXPECT_TRUE(bench.RunIsTrue(
      "globalThis.win = __web0Bind('window');"
      " typeof win.send === 'function'"
      " && typeof win.onHostMsg === 'function'"
      " && typeof win.onMsg === 'undefined'"
      " && typeof win.postHost === 'undefined'"
      " && typeof win.self === 'undefined'"
      " && typeof win.open === 'function'"
      " && typeof win.bounds === 'function'"));
  v8::Local<v8::Value> object_value = bench.Run("__web0Bind('window')");
  ASSERT_TRUE(object_value->IsObject());
  v8::Local<v8::Object> object = object_value.As<v8::Object>();
  for (const BuiltinExport* entry : *first) {
    v8::Local<v8::Value> value;
    ASSERT_TRUE(object->Get(bench.context, StringOf(bench.isolate, entry->name))
                    .ToLocal(&value))
        << entry->name;
    EXPECT_FALSE(value->IsUndefined()) << entry->name;
  }
}

TEST_F(Web0PluginV8Test, APageSelfIsSynchronous) {
  // The grant of the frame token names the window the page speaks for: the
  // synchronous `self()` reads it and answers the opaque handle, with no call
  // of the UI thread behind it (1303, 1703).
  GrantReset();
  GrantPublish(0, 0, 7, AppPageCap(), "app://localhost");
  {
    Bench bench(test_isolate());
    EXPECT_TRUE(bench.RunIsTrue(
        "globalThis.win = __web0Bind('window');"
        " const w = win.self();"
        " w instanceof Object && typeof w.then !== 'function'"
        " && typeof win.bounds === 'function'"
        " && typeof win.send === 'undefined'"
        " && typeof win.onHostMsg === 'undefined'"));
    v8::Local<v8::Value> self = bench.Run("win.self()");
    ASSERT_TRUE(self->IsObject());
    EXPECT_FALSE(self->IsPromise());
    EXPECT_EQ(7, BuiltinWindowIdOf(bench.context, self));
    // The handle came from the grant, not from a call the UI thread answered.
    EXPECT_EQ(0u, bench.runner->NumPendingTasks());
  }
  GrantReset();
}

TEST_F(Web0PluginV8Test, TheMainScriptHearsTheHostMessages) {
  // `onHostMsg` of the startup script subscribes in its own context, on an id
  // of the same space as the page subscriptions, and needs no UI thread
  // (1303, 1703).
  Bench host(test_isolate(), CallerKind::kHost);
  EXPECT_TRUE(host.RunIsTrue(
      "globalThis.win = __web0Bind('window');"
      " globalThis.sub = win.onHostMsg(['probe'], (from, value) => {});"
      " typeof sub === 'number' && sub > 0"));
  EXPECT_EQ(0u, host.runner->NumPendingTasks());
  const int64_t subscription = host.RunInt("sub");
  EXPECT_GT(subscription, 0);
  // One `off` answers it, and the list of the context goes empty.
  EXPECT_TRUE(host.RunIsTrue("win.off(sub); true"));
}

// The halves of the message channel on real bytes (2002): the clone of one
// context reads back in another, the buffers of a transfer list ride as
// their backing stores, and the cap of the channel counts them with the
// bytes of the wire.

TEST_F(Web0PluginV8Test, TheCloneCarriesTheShapesOfTheChannel) {
  std::vector<uint8_t> bytes;
  std::vector<std::shared_ptr<v8::BackingStore>> store_li;
  {
    Bench host(test_isolate(), CallerKind::kHost);
    v8::Local<v8::Value> value = host.Run(
        "({m: new Map([['a', 1]]), s: new Set([2, 1]),"
        " u: new Uint8Array([1, 2, 3]),"
        " o: {n: {deep: [true, 'x']}}, none: undefined})");
    ASSERT_TRUE(SerializeMsgValue(host.isolate, host.context, value, {}, &bytes,
                                  &store_li));
  }
  EXPECT_TRUE(store_li.empty());
  {
    Bench page(test_isolate());
    v8::Local<v8::Value> back;
    ASSERT_TRUE(DeserializeMsgValue(page.isolate, page.context, bytes, store_li,
                                    &back));
    ASSERT_TRUE(page.context->Global()
                    ->Set(page.context, StringOf(page.isolate, "msg"), back)
                    .FromMaybe(false));
    EXPECT_TRUE(page.RunIsTrue(
        "msg.m instanceof Map && msg.m.get('a') === 1"
        " && msg.s.has(2) && msg.s.size === 2"
        " && msg.u instanceof Uint8Array && msg.u[2] === 3"
        " && msg.o.n.deep[0] === true && msg.o.n.deep[1] === 'x'"
        " && msg.none === undefined"));
  }
}

TEST_F(Web0PluginV8Test, AViewOverAMovedBufferReadsBack) {
  Bench host(test_isolate(), CallerKind::kHost);
  v8::Local<v8::Value> buffer = host.Run(
      "globalThis.ab = new Uint8Array([4, 5, 6, 7]).buffer;"
      " globalThis.v = new Uint8Array(ab, 1, 2); ab");
  ASSERT_TRUE(buffer->IsArrayBuffer());
  std::vector<uint8_t> bytes;
  std::vector<std::shared_ptr<v8::BackingStore>> store_li;
  ASSERT_TRUE(SerializeMsgValue(host.isolate, host.context, host.Run("v"),
                                {buffer.As<v8::ArrayBuffer>()}, &bytes,
                                &store_li));
  ASSERT_EQ(store_li.size(), 1u);
  // The detachment is the call site's, after the cap of the channel took the
  // message: the sender holds no byte from here on, and its views read as
  // empty (2002).
  buffer.As<v8::ArrayBuffer>()->Detach(v8::Local<v8::Value>()).Check();
  EXPECT_TRUE(host.RunIsTrue("ab.byteLength === 0 && v.byteLength === 0"));
  Bench page(test_isolate());
  v8::Local<v8::Value> back;
  ASSERT_TRUE(DeserializeMsgValue(page.isolate, page.context, bytes, store_li,
                                  &back));
  ASSERT_TRUE(page.context->Global()
                  ->Set(page.context, StringOf(page.isolate, "msg"), back)
                  .FromMaybe(false));
  EXPECT_TRUE(page.RunIsTrue(
      "msg instanceof Uint8Array && msg.length === 2 && msg[0] === 5"
      " && msg.buffer instanceof ArrayBuffer && msg.buffer.byteLength === 4"));
}

// One message of the channel of a test: the channel and the bytes, and no
// store (2002).
HostMessage MsgOf(std::string_view channel, std::vector<uint8_t> bytes) {
  HostMessage message;
  message.channel = std::string(channel);
  message.bytes = std::move(bytes);
  return message;
}

TEST_F(Web0PluginV8Test, ATransferListOfWrongBuffersIsRefused) {
  GrantReset();
  GrantPublish(0, 0, 7, AppPageCap() | *CapOfName("msg:host"),
               "app://localhost");
  Bench page(test_isolate());
  ASSERT_TRUE(page.RunIsTrue("globalThis.win = __web0Bind('window'); true"));
  EXPECT_EQ("TypeError",
            page.RunText("let name = '';"
                         " try { win.postHost('ch', {}, [{}]); }"
                         " catch (e) { name = e.name; } name"));
  // A list that breaks in the middle refuses before anything moved: the
  // buffers of it stay whole (2002).
  EXPECT_TRUE(page.RunIsTrue(
      "const ab = new Uint8Array([9]).buffer;"
      " let refused = false;"
      " try { win.postHost('ch', ab, [ab, 1]); } catch (e) {"
      "   refused = e instanceof TypeError;"
      " }"
      " refused && ab.byteLength === 1"));
  // One store, one id: a buffer named twice is the caller's slip, and the
  // list refuses it instead of folding the two entries into one (2002).
  EXPECT_EQ(
      "the transfer list names each ArrayBuffer once",
      page.RunText("const ab = new Uint8Array([7]).buffer;"
                   " let said = '';"
                   " try { win.postHost('ch', ab, [ab, ab]); }"
                   " catch (e) { said = e.message; }"
                   " said || ('kept:' + ab.byteLength)"));
  // A buffer that went already carries no bytes: the list refuses it, with
  // its own word for it, never a quiet empty store (2002).
  EXPECT_EQ(
      "the transfer list takes ArrayBuffers that still hold their bytes",
      page.RunText("const gone = new Uint8Array(8).buffer;"
                   " const fresh = gone.transfer();"
                   " let said = '';"
                   " try { win.postHost('ch', gone, [gone]); }"
                   " catch (e) { said = e.message; }"
                   " said || ('kept:' + gone.byteLength)"));
  GrantReset();
}

TEST_F(Web0PluginV8Test, AMessageTheServiceRefusesMovesNothing) {
  GrantReset();
  GrantPublish(0, 0, 7, AppPageCap() | *CapOfName("msg:host"),
               "app://localhost");
  Bench page(test_isolate());
  ASSERT_TRUE(page.RunIsTrue("globalThis.win = __web0Bind('window'); true"));
  // No startup script is up: the post is refused, the page hears it, and the
  // buffer of the ask keeps its bytes (2002).
  EXPECT_TRUE(page.RunIsTrue(
      "const ab = new Uint8Array(8).buffer;"
      " let refused = '';"
      " try { win.postHost('ch', ab, [ab]); } catch (e) { refused = e.name; }"
      " refused === 'StateError' && ab.byteLength === 8"));
  Bench host(test_isolate(), CallerKind::kHost);
  ASSERT_TRUE(host.RunIsTrue("globalThis.win = __web0Bind('window'); true"));
  // The handle of the window the send names (1303).
  ASSERT_TRUE(host.context->Global()
                  ->Set(host.context, StringOf(host.isolate, "hw"),
                        BuiltinWindowHandle(host.isolate, host.context, 5, 1))
                  .FromMaybe(false));
  {
    HostServiceTest fx;
    // The benches are the channel of this test; the contexts of the fixture
    // are not, and the fake hub is the UI side while they run.
    HostService::Get().UnregisterContext(fx.page);
    fx.RegisterHost();
    HostService::Get().SetUi(&fx.ui);
    // The hub of the test never drains: the channel of the posts fills to
    // its cap, and the newest ask is the one that goes (1303, 2002). The
    // bench of the page is the sender of the fill.
    for (size_t at = 0; at < kHostMessageInFlightMax; ++at) {
      ASSERT_TRUE(HostService::Get().PostHostMessage(
          page.plugin->host_id(), MsgOf("chan", {1})));
    }
    EXPECT_TRUE(page.RunIsTrue(
        "const ab = new Uint8Array(8).buffer;"
        " let refused = '';"
        " try { win.postHost('ch', ab, [ab]); } catch (e) { refused = e.name; }"
        " refused === 'StateError' && ab.byteLength === 8"));
    // The sends to the pages fill their own cap the same way, and a send the
    // hub does not take moves nothing either (2002).
    for (size_t at = 0; at < kHostMessageInFlightMax; ++at) {
      ASSERT_TRUE(HostService::Get().SendToPage(fx.host, 5, MsgOf("chan", {1})));
    }
    {
      // The send of the script runs in its own context, as it does on the
      // thread of the script.
      v8::Context::Scope host_scope(host.context);
      EXPECT_TRUE(host.RunIsTrue(
          "const ab = new Uint8Array(8).buffer;"
          " let refused = '';"
          " try { win.send(hw, 'ch', ab, [ab]); } catch (e) {"
          "   refused = e.name;"
          " }"
          " refused === 'StateError' && ab.byteLength === 8"));
    }
  }
  GrantReset();
}

TEST_F(Web0PluginV8Test, AnAskTheCapRefusesMovesNothing) {
  GrantReset();
  GrantPublish(0, 0, 7, AppPageCap() | *CapOfName("msg:host"),
               "app://localhost");
  Bench page(test_isolate());
  ASSERT_TRUE(page.RunIsTrue("globalThis.win = __web0Bind('window'); true"));
  // A buffer the cap of the channel refuses leaves its sender whole: the
  // wire bytes and the store count together, so even the buffer of exactly
  // the cap is over it with a few bytes of wire, and the RangeError is the
  // answer with no byte moved (2002).
  EXPECT_TRUE(page.RunIsTrue(
      "const ab = new Uint8Array(1048576).buffer;"
      " let refused = '';"
      " try { win.postHost('ch', ab, [ab]); } catch (e) { refused = e.name; }"
      " refused === 'RangeError' && ab.byteLength === 1048576"));
  GrantReset();
}

TEST_F(Web0PluginV8Test, ThePageMovesAStoreToTheScript) {
  GrantReset();
  GrantPublish(0, 0, 7, AppPageCap() | *CapOfName("msg:host"),
               "app://localhost");
  Bench page(test_isolate());
  ASSERT_TRUE(page.RunIsTrue(
      "globalThis.win = __web0Bind('window');"
      " globalThis.ab = new Uint8Array([1, 2, 3]).buffer;"
      " typeof win.postHost === 'function'"));
  Bench host(test_isolate(), CallerKind::kHost);
  ASSERT_TRUE(host.RunIsTrue(
      "globalThis.win = __web0Bind('window');"
      " globalThis.heard = null;"
      " win.onHostMsg(['x'], (from, value) => { globalThis.heard = value; });"
      " true"));
  {
    HostServiceTest fx;
    // The benches are the channel of this test; the contexts of the fixture
    // are not, and the fake hub is the UI side while they run.
    HostService::Get().UnregisterContext(fx.page);
    HostService::Get().SetUi(&fx.ui);
    {
      // The call of the page runs in its own context, as it does on the
      // thread of the page.
      v8::Context::Scope page_scope(page.context);
      EXPECT_TRUE(page.RunIsTrue(
          "win.postHost('x', ab, [ab]); ab.byteLength === 0"));
    }
    fx.ui.runner_->RunPendingTasks();
    EXPECT_EQ(host.runner->NumPendingTasks(), 1u);
    host.runner->RunPendingTasks();
  }
  {
    v8::Context::Scope host_scope(host.context);
    EXPECT_TRUE(host.RunIsTrue(
        "heard instanceof ArrayBuffer && heard.byteLength === 3"
        " && new Uint8Array(heard).join(',') === '1,2,3'"));
  }
  GrantReset();
}

TEST_F(Web0PluginV8Test, TheScriptMovesAStoreToThePage) {
  GrantReset();
  GrantPublish(0, 0, 7, AppPageCap() | *CapOfName("msg:host"),
               "app://localhost");
  Bench page(test_isolate());
  Bench host(test_isolate(), CallerKind::kHost);
  ASSERT_TRUE(page.RunIsTrue(
      "globalThis.win = __web0Bind('window');"
      " globalThis.heard = null;"
      " win.onMsg(['x'], (channel, value) => {"
      "   globalThis.heard = [channel, value];"
      " });"
      " true"));
  ASSERT_TRUE(host.RunIsTrue(
      "globalThis.win = __web0Bind('window');"
      " globalThis.ab = new Uint8Array([1, 2, 3]).buffer;"
      " typeof win.send === 'function'"));
  // The handle of the window the send names (1303).
  ASSERT_TRUE(host.context->Global()
                  ->Set(host.context, StringOf(host.isolate, "hw"),
                        BuiltinWindowHandle(host.isolate, host.context, 5, 1))
                  .FromMaybe(false));
  {
    HostServiceTest fx;
    HostService::Get().UnregisterContext(fx.page);
    HostService::Get().SetUi(&fx.ui);
    {
      // The send of the script runs in its own context, as it does on the
      // thread of the script.
      v8::Context::Scope host_scope(host.context);
      EXPECT_TRUE(host.RunIsTrue(
          "win.send(hw, 'x', ab, [ab]); ab.byteLength === 0"));
    }
    // One ask, one task of the UI thread, and the store in it (2002).
    fx.ui.runner_->RunPendingTasks();
    ASSERT_EQ(fx.ui.sent, 1);
    EXPECT_EQ(fx.ui.sent_store_sizes, std::vector<size_t>({3}));
    // The hub hands the message to the page of the frame token, as the
    // client does (2002).
    EXPECT_TRUE(
        HostService::Get().DeliverToPage(0, 0, std::move(fx.ui.sent_msg)));
    page.runner->RunPendingTasks();
  }
  {
    v8::Context::Scope page_scope(page.context);
    EXPECT_TRUE(page.RunIsTrue(
        "heard[0] === 'x' && heard[1] instanceof ArrayBuffer"
        " && heard[1].byteLength === 3"
        " && new Uint8Array(heard[1]).join(',') === '1,2,3'"));
  }
  GrantReset();
}

TEST_F(Web0PluginV8Test, AStoreCountsIntoTheCapOfTheChannel) {
  HostServiceTest fx;
  fx.RegisterHost();
  std::shared_ptr<v8::BackingStore> store(
      v8::ArrayBuffer::NewBackingStore(
          test_isolate(), kHostMessageByteMax - 4,
          v8::BackingStoreInitializationMode::kZeroInitialized,
          v8::BackingStoreOnFailureMode::kReturnNull));
  ASSERT_NE(store, nullptr);
  // The bytes of the wire and the ones of the store count together, so the
  // two of them at the cap go, and one more byte is refused (2002).
  {
    HostMessage message;
    message.channel = "chan";
    message.bytes = {1, 2, 3, 4};
    message.store_li.push_back(store);
    EXPECT_TRUE(HostService::Get().SendToPage(fx.host, 5, std::move(message)));
  }
  fx.ui.runner_->RunPendingTasks();
  EXPECT_EQ(fx.ui.sent_store_sizes,
            std::vector<size_t>({kHostMessageByteMax - 4}));
  {
    HostMessage message;
    message.channel = "chan";
    message.bytes = {1, 2, 3, 4, 5};
    message.store_li.push_back(store);
    EXPECT_FALSE(HostService::Get().SendToPage(fx.host, 5, std::move(message)));
  }
  // The posts of a page count the same way.
  std::shared_ptr<v8::BackingStore> full(
      v8::ArrayBuffer::NewBackingStore(
          test_isolate(), kHostMessageByteMax,
          v8::BackingStoreInitializationMode::kZeroInitialized,
          v8::BackingStoreOnFailureMode::kReturnNull));
  ASSERT_NE(full, nullptr);
  {
    HostMessage message;
    message.channel = "chan";
    message.bytes = {1};
    message.store_li.push_back(full);
    EXPECT_FALSE(
        HostService::Get().PostHostMessage(fx.page, std::move(message)));
  }
  EXPECT_EQ(fx.ui.runner_->NumPendingTasks(), 0u);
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
  // context (0308). The id of the channel carries the kind of the entry in its
  // high byte (1707), so it crosses to JS as a BigInt past the range of a
  // double.
  ASSERT_TRUE(bench.RunIsTrue(
      "globalThis.answer = -1;"
      " const sub = demo.listen((n) => { globalThis.answer = n * 2;"
      "   demo.mark_thread(); return n + 1; });"
      " typeof sub === 'bigint' && sub > 0"));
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
  // The drops of the channels before this one are the baseline: the process
  // keeps the counter across the tests of the suite.
  const int64_t drops_before = bench.RunInt("demo.channel_drops()");
  EXPECT_EQ(drops_before + 1, bench.RunInt("demo.forget_channel()"));
  EXPECT_EQ(drops_before + 1, bench.RunInt("demo.channel_drops()"));
  bench.runner->RunPendingTasks();
  EXPECT_EQ(6, bench.RunInt("answer"));
}

TEST_F(Web0PluginV8Test, ChannelClosedAfterContextClose) {
  // The context of the first bench closes with its channel: the close marks
  // the channel entry `closed` (2401), and the post of the next context
  // answers `ERR_CLOSED` (0308, callback.cc). The refusal carries no detail
  // of its own, so the page reads the one default text of `ERR_CLOSED`, the
  // same on the host (status.h) and the SDK (error.rs): "the resource is
  // closed".
  {
    Bench bench(test_isolate());
    bench.Run("demo.listen(() => 0)");
  }
  Bench bench(test_isolate());
  v8::Local<v8::Promise> promise = bench.Run("demo.ping(3)").As<v8::Promise>();
  bench.PumpToSettle(promise);
  ASSERT_EQ(v8::Promise::kRejected, promise->State());
  EXPECT_EQ("the resource is closed",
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
  // counts below name the drops of this test alone.
  isolate_->RequestGarbageCollectionForTesting(
      v8::Isolate::kFullGarbageCollection);
  isolate_->RequestGarbageCollectionForTesting(
      v8::Isolate::kFullGarbageCollection);
  const int64_t drops_before = bench.RunInt("demo.counter_drops()");
  // The accounting is of the process, not of this test: the baseline is what
  // the tests before it left.
  const int64_t external_before =
      v8::ExternalMemoryAccounter::
          GetTotalAmountOfExternalAllocatedMemoryForTesting(isolate_);
  // A hundred wrappers the page holds no more: the weak callback of each
  // drops the value of the plugin (0304).
  bench.Run("for (let i = 0; i < 100; ++i) { demo.bump(demo.make(), 2); }");
  isolate_->RequestGarbageCollectionForTesting(
      v8::Isolate::kFullGarbageCollection);
  // The second pass of the weak callbacks runs within the collection; the
  // second collection only covers a collector that defers them.
  isolate_->RequestGarbageCollectionForTesting(
      v8::Isolate::kFullGarbageCollection);
  EXPECT_EQ(drops_before + 100, bench.RunInt("demo.counter_drops()"));
  // The bytes the wrappers reported left the accounting of the isolate with
  // them (0304): the count is back to what it was.
  EXPECT_EQ(external_before,
            v8::ExternalMemoryAccounter::
                GetTotalAmountOfExternalAllocatedMemoryForTesting(isolate_));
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
  EXPECT_EQ(0, bench.RunInt("demo.reset_calls(); demo.fast_entries()"));
  EXPECT_EQ(49995000, bench.RunInt(
                          "let s = 0;"
                          " for (let i = 0; i < 10000; ++i)"
                          " { s += demo.heat(i, 0); }"
                          " s"));
  // The body of `heat` ran ten thousand times, and the counter of the fast
  // entry is where the entry ran: a call site TurboFan optimized takes the
  // fast entry, and the calls before it took the slow one. The counter lives
  // in `fast_run`, so no slow call of the body grows it.
  EXPECT_EQ(10000, bench.RunInt("demo.fast_calls()"));
  const int64_t fast_entries = bench.RunInt("demo.fast_entries()");
  EXPECT_GT(fast_entries, 0);
  EXPECT_LE(fast_entries, 10000);
  // The 64 bit integer crosses as a BigInt on the slow entry: `heat2` takes
  // no fast entry (0307), and the strict equality pins the clone of the
  // value that went over the boundary.
  EXPECT_TRUE(bench.RunIsTrue(
      "demo.heat2(1152921504606846976n) === 1152921504606846976n"));
  // The slow control: a function that answers a `String` has no fast entry,
  // and every one of ten thousand calls lands on the slow one, where the
  // counter of the fast entry does not move.
  EXPECT_EQ(10000, bench.RunInt(
                       "demo.reset_calls();"
                       " for (let i = 0; i < 10000; ++i)"
                       " { demo.heat_slow(i); }"
                       " demo.slow_calls()"));
  EXPECT_EQ(0, bench.RunInt("demo.fast_entries()"));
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

TEST_F(Web0PluginV8Test, FastMethodEntryHit) {
  Bench bench(test_isolate());
  // A method of a resource with scalar arguments takes the fast call: the
  // thunk of the host unwraps the receiver, and the entry borrows it through
  // the host and gives it back. The warm loop runs until the optimized call
  // site reports the fast entry, and the counted run after it reaches it.
  v8::Local<v8::Value> outcome = bench.Run(
      "const c = demo.make();"
      "function drive(n) {"
      " let last = 0;"
      " for (let i = 0; i < n; ++i) { last = c.bump(1); }"
      " return last;"
      "}"
      "demo.reset_calls();"
      "const deadline = Date.now() + 5000;"
      "while (demo.fast_entries() === 0 && Date.now() < deadline) { drive(100); }"
      "const before = c.count();"
      "demo.reset_calls();"
      "const last = drive(1000);"
      "[before, last, demo.fast_entries()]");
  ASSERT_TRUE(outcome->IsArray());
  v8::Local<v8::Array> triple = outcome.As<v8::Array>();
  v8::Local<v8::Value> before;
  v8::Local<v8::Value> last;
  v8::Local<v8::Value> fast;
  ASSERT_TRUE(triple->Get(bench.context, 0).ToLocal(&before));
  ASSERT_TRUE(triple->Get(bench.context, 1).ToLocal(&last));
  ASSERT_TRUE(triple->Get(bench.context, 2).ToLocal(&fast));
  EXPECT_EQ(1000, LocalInt(test_isolate(), bench.context, last) -
                      LocalInt(test_isolate(), bench.context, before));
  EXPECT_GT(LocalInt(test_isolate(), bench.context, fast), 0);
}

TEST_F(Web0PluginV8Test, FastEntryFailsAfterClose) {
  Bench bench(test_isolate());
  // Warm the call site: the loop below reaches the fast entry, which the
  // counter of the plugin reports.
  EXPECT_EQ(49995000, bench.RunInt(
                          "demo.reset_calls();"
                          "globalThis.drive = function(n) {"
                          " let s = 0;"
                          " for (let i = 0; i < n; ++i) { s += demo.heat(i, 0); }"
                          " return s;"
                          "};"
                          " drive(10000)"));
  EXPECT_GT(bench.RunInt("demo.fast_entries()"), 0);
  // The context of the function goes away, and the optimized call site of
  // `drive` still names it: the fast entry finds no env, and the host throws
  // on the isolate of the call, where the function outlived its context
  // (0311, item 3).
  bench.plugin->Release();
  v8::Local<v8::Value> drive;
  ASSERT_TRUE(bench.context->Global()
                  ->Get(bench.context,
                        v8::String::NewFromUtf8Literal(test_isolate(),
                                                       "drive"))
                  .ToLocal(&drive));
  ASSERT_TRUE(drive->IsFunction());
  v8::Local<v8::Value> arg = v8::Integer::New(test_isolate(), 1);
  v8::TryCatch try_catch(test_isolate());
  v8::Local<v8::Value> answer;
  const bool called = drive.As<v8::Function>()
                          ->Call(bench.context, bench.context->Global(), 1,
                                 &arg)
                          .ToLocal(&answer);
  EXPECT_FALSE(called);
  ASSERT_TRUE(try_catch.HasCaught());
  EXPECT_EQ("the plugin context is gone",
            LocalText(test_isolate(), try_catch.Exception()));
  try_catch.Reset();
}

TEST_F(Web0PluginV8Test, FastTextReadsLatin1AsUtf8) {
  Bench bench(test_isolate());
  // The one byte form of V8 is Latin-1: U+00A0 is one byte there and two in
  // UTF-8, and the fast entry reads the same length the slow entry does. The
  // read before the loop is the slow entry; the loop is optimized by TurboFan,
  // and its fast entry reads the Latin-1 text of the same call.
  v8::Local<v8::Value> outcome = bench.Run(
      "demo.reset_calls();"
      "const slow = demo.text_len('a\\u00a0b');"
      "let sum = 0;"
      "for (let i = 0; i < 10000; ++i) {"
      " sum += demo.text_len('a\\u00a0b');"
      "}"
      "[slow, sum]");
  ASSERT_TRUE(outcome->IsArray());
  v8::Local<v8::Array> pair = outcome.As<v8::Array>();
  v8::Local<v8::Value> slow;
  v8::Local<v8::Value> sum;
  ASSERT_TRUE(pair->Get(bench.context, 0).ToLocal(&slow));
  ASSERT_TRUE(pair->Get(bench.context, 1).ToLocal(&sum));
  EXPECT_EQ(4, LocalInt(test_isolate(), bench.context, slow));
  EXPECT_EQ(40000, LocalInt(test_isolate(), bench.context, sum));
  // The count of the fast entry is not asserted here: whether the loop of a
  // repeated run optimizes within its ten thousand turns is a matter of the
  // tiering budget of the isolate. The entry of the text is asserted where
  // the SDK calls it directly, and in `FastEntryHit`.
}

TEST_F(Web0PluginV8Test, FastIntegerRangesLikeTheSlowEntry) {
  Bench bench(test_isolate());
  const Plugin* demo = PluginHost::Get().Find("demo");
  ASSERT_NE(demo, nullptr);
  bool echo_found = false;
  for (const PluginFunction& fn : demo->fn_li) {
    if (fn.name == "echo_u32") {
      echo_found = true;
      EXPECT_NE(fn.fast_entry, nullptr);
    }
  }
  EXPECT_TRUE(echo_found);
  // The same values on the two entries: the slow one at a call site no
  // optimized code reaches, the fast one at a loop TurboFan optimized, whose
  // last iteration hands the value to the same call. The answers and the
  // errors are compared, text and all (0311, item 2b). Whether the ten
  // thousand turns of one loop reach the optimized code is a matter of the
  // tiering budget of the isolate: TurboFan compiles the loop in the
  // background, and a repeated run of the suite may sit on that queue, so the
  // loop below warms until the fast entry is seen, and the compared calls run
  // after it.
  v8::Local<v8::Value> outcome = bench.Run(
      "function read(f, v) {"
      " try { return 'ok:' + f(v); }"
      " catch (e) { return e.name + '|' + e.message; }"
      "}"
      "const slow = [read(demo.echo_u32, 7), read(demo.echo_u32, 3.5),"
      " read(demo.echo_u32, 4294967296), read(demo.echo_u32, -1)].join(';');"
      // The slow calls are no part of the count the warm-up reads.
      "demo.reset_calls();"
      "function drive(v) {"
      " let last = 0;"
      " for (let i = 0; i < 10000; ++i) {"
      "  last = demo.echo_u32(i < 9999 ? 1 : v);"
      " }"
      " return last;"
      "}"
      // A queue busy with the compilations of the tests before this one can
      // hold the optimized code past the first loop; the wait is bounded, and
      // a fast entry that never comes is the failure of the test.
      "const deadline = Date.now() + 5000;"
      "while (demo.fast_entries() === 0 && Date.now() < deadline) { drive(1); }"
      // Only the compared calls count from here: every one of them reaches the
      // fast entry the warm-up saw.
      "demo.reset_calls();"
      "const fast = [read(drive, 7), read(drive, 3.5),"
      " read(drive, 4294967296), read(drive, -1)].join(';');"
      "slow + '\\n' + fast");
  ASSERT_TRUE(outcome->IsString());
  const std::string both = LocalText(test_isolate(), outcome);
  const std::string expected =
      "ok:7;"
      "TypeError|echo_u32: the argument \"a\" wants integer, got number;"
      "RangeError|echo_u32: the argument \"a\" is out of the range of u32;"
      "RangeError|echo_u32: the argument \"a\" is out of the range of u32";
  EXPECT_EQ(expected + "\n" + expected, both);
  EXPECT_GT(bench.RunInt("demo.fast_entries()"), 0);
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

// The seed of `open` of the startup script: the host, with every capability
// and the defaults of the client.
WindowOp OpenSeed() {
  WindowOp seed;
  seed.cap = AppPageCap();
  seed.caller_cap = AllCap();
  seed.caller_is_host = true;
  return seed;
}

// Reads one options object over the seed of the startup script.
bool ReadOp(Bench& bench,
            std::string_view source,
            WindowOp* out,
            std::string* error) {
  WindowOp seed = OpenSeed();
  return ReadWindowOp(bench.plugin.get(), bench.Run(source), &seed, out,
                      error);
}

TEST_F(Web0PluginV8Test, WindowOpTakesTheFieldsOfTheAbi) {
  Bench bench(test_isolate());
  WindowOp op;
  std::string error;
  ASSERT_TRUE(ReadOp(
      bench,
      "({url: 'index.html', width: 300, height: 160, min_width: 10,"
      " min_height: 20, max_width: 500, max_height: 600, x: 4, y: 5,"
      " title: 'T', background: 0x11223344, show: false, fullscreen: true})",
      &op, &error))
      << error;
  EXPECT_EQ(op.url, "index.html");
  EXPECT_TRUE(op.url_have);
  EXPECT_EQ(op.bounds.width, 300);
  EXPECT_EQ(op.bounds.height, 160);
  EXPECT_EQ(op.limit.x, 10);
  EXPECT_EQ(op.limit.y, 20);
  EXPECT_EQ(op.limit.width, 500);
  EXPECT_EQ(op.limit.height, 600);
  EXPECT_TRUE(op.origin_have);
  EXPECT_EQ(op.origin.x, 4);
  EXPECT_EQ(op.origin.y, 5);
  EXPECT_FALSE(op.center);
  EXPECT_EQ(op.window_title, "T");
  EXPECT_EQ(op.background, 0x11223344u);
  EXPECT_TRUE(op.background_have);
  EXPECT_FALSE(op.show);
  EXPECT_NE(op.shape & WEB0_PL_SHAPE_FULLSCREEN, 0u);
  EXPECT_NE(op.shape_have & WEB0_PL_SHAPE_FULLSCREEN, 0u);
  EXPECT_EQ(op.trust, WEB0_PL_TRUST_APP);
  EXPECT_EQ(op.nav, WEB0_PL_NAV_EXTERNAL);
  EXPECT_EQ(op.cap, AppPageCap());
}

TEST_F(Web0PluginV8Test, WindowOpReadsTheInternedKeys) {
  Bench bench(test_isolate());
  WindowOp seed = OpenSeed();
  WindowOp op;
  std::string error;
  v8::Local<v8::Value> options = bench.Run("({url: 'a', cap_li: ['win:read']})");
  // The keys of the fixed fields are made when the context is made: a read of
  // the options adds no key to the context (2302).
  const size_t key_count = bench.plugin->key_li().size();
  ASSERT_TRUE(ReadWindowOp(bench.plugin.get(), options, &seed, &op, &error))
      << error;
  EXPECT_EQ(bench.plugin->key_li().size(), key_count);
}

TEST_F(Web0PluginV8Test, WindowOpZeroKeepsTheDefaults) {
  Bench bench(test_isolate());
  WindowOp op;
  std::string error;
  ASSERT_TRUE(ReadOp(bench,
                     "({url: 'a', width: 0, height: 0, min_width: 0,"
                     " min_height: 0, max_width: 0, max_height: 0})",
                     &op, &error))
      << error;
  EXPECT_EQ(op.bounds.width, 0);
  EXPECT_EQ(op.bounds.height, 0);
  EXPECT_EQ(op.limit.x, 0);
  EXPECT_EQ(op.limit.y, 0);
  EXPECT_EQ(op.limit.width, 0);
  EXPECT_EQ(op.limit.height, 0);
  EXPECT_TRUE(op.center);
  EXPECT_TRUE(op.show);
}

TEST_F(Web0PluginV8Test, WindowOpRefusesWhatIsNoAbiOption) {
  Bench bench(test_isolate());
  for (const char* source :
       {"({url: 'a', trust: 'app'})", "({url: 'a', nav: 'external'})",
        "({url: 'a', trust: 9})", "({url: 'a', nav: 9})",
        "({url: 'a', mode: 9})", "({url: 'a', width: 3.5})",
        "({url: 'a', show: 1})", "({url: 'a', title: 3})",
        "({url: 'a', cap_li: ['nope']})", "({url: 'a', cap_li: 'win:read'})",
        "({url: 3})", "({url: 'a', x: 1})", "3"}) {
    WindowOp op;
    std::string error;
    EXPECT_FALSE(ReadOp(bench, source, &op, &error)) << source;
    EXPECT_FALSE(error.empty()) << source;
  }
}

TEST_F(Web0PluginV8Test, WindowOpOfAPageKeepsItsGrant) {
  Bench bench(test_isolate());
  const std::optional<CapSet> read = CapOfName("win:read");
  ASSERT_TRUE(read);
  WindowOp seed;
  seed.caller_cap = *read;
  seed.caller_is_host = false;
  WindowOp op;
  std::string error;
  ASSERT_TRUE(ReadWindowOp(
      bench.plugin.get(),
      bench.Run("({url: 'a', cap_li: ['win:write', 'msg:host']})"), &seed,
      &op, &error))
      << error;
  // A page never grants more than its window holds: `cap_li` is the word of
  // the startup script and of a `new_window` answer (1602, 1604).
  EXPECT_EQ(op.cap, AppPageCap() & *read);
}

TEST_F(Web0PluginV8Test, WindowOpKeepsTheUrlOfTheRequest) {
  Bench bench(test_isolate());
  WindowOp seed = OpenSeed();
  seed.url = "https://example.com/next";
  WindowOp op;
  std::string error;
  ASSERT_TRUE(ReadWindowOp(bench.plugin.get(), bench.Run("({width: 10})"),
                           &seed, &op, &error))
      << error;
  EXPECT_EQ(op.url, "https://example.com/next");
  EXPECT_FALSE(op.url_have);
}

TEST_F(Web0PluginV8Test, WindowOpTakesTheGrantsOfTheScript) {
  Bench bench(test_isolate());
  WindowOp op;
  std::string error;
  ASSERT_TRUE(ReadOp(bench, "({url: 'a', cap_li: ['win:read', 'msg:host']})",
                     &op, &error))
      << error;
  const std::optional<CapSet> read = CapOfName("win:read");
  const std::optional<CapSet> msg = CapOfName("msg:host");
  ASSERT_TRUE(read);
  ASSERT_TRUE(msg);
  EXPECT_EQ(op.cap, *read | *msg);
}

}  // namespace
}  // namespace web0
