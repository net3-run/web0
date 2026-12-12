// Copyright 2026 The web0 Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The plugin modules of the startup script (1609): `loadPlugin` names the
// plugins of the process, a module import binds their functions to the
// context of the script, a name that was not loaded is no module, the table
// of the plugins does not move after the first module, and the end of the
// runtime unregisters the context of the plugins.
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/test/task_environment.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/url_util.h"
#include "web0/client/app_url.h"
#include "web0/client/config.h"
#include "web0/client/host/host_services.h"
#include "web0/client/host/runtime.h"
#include "web0/client/plugin_platform.h"
#include "web0/client/site.h"
#include "web0/client/test/v8_env.h"
#include "web0/plugin/cap.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/plugin_host.h"

namespace web0 {

// The platform of the test (1704): the startup script is the one trusted
// source of the process, and the answers of the client are the ones the config
// of the test carries. The policy of a page stays out of it: the script
// imports its plugins through `loadPlugin` alone, never through a rule of
// `allow`.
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
  std::vector<std::string> ArgLi() const override {
    return GetConfig().arg_li;
  }
  std::string Name() const override { return ClientName(); }
  std::string AppDir() const override { return web0::AppDir(); }
  std::string ExeDir() const override { return web0::ExeDir(); }
  std::string Version() const override { return ClientVersion(); }
};

const TestPlatform kTestPlatform;

namespace host {

namespace {

// One run of a startup script: what it ended with, and what it said.
struct ScriptRun {
  bool ok = false;
  std::string error;
  std::string out;
};

class RuntimeTest : public testing::Test {
 public:
  static void SetUpTestSuite() {
    // The plugin layer reads the client through `Platform()`: the test puts
    // its own answers in the place of the client's (1704).
    SetPlatformForTest(&kTestPlatform);
    // `app://localhost` is the origin of the tests, and an origin at all only
    // where `app` is a standard scheme: the client lists it in its content
    // client, and the test lists it here, before anything locks the lists.
    url::AddStandardScheme(
        "app", url::SCHEME_WITH_HOST_PORT_AND_USER_INFORMATION);
    // The test binary has no browser to initialize V8: the fixture does it
    // once, as the renderer of the client does before the host starts. The
    // runtime makes the isolate of the script itself, so the fixture only
    // starts the platform of gin and leaves the flags open (1709).
    V8Env::Options options;
    options.freeze_flags = false;
    options.gin = true;
    v8_env_ = new V8Env(options);
  }

  static void TearDownTestSuite() {
    delete v8_env_;
    v8_env_ = nullptr;
  }

 protected:
  void SetUp() override {
    ASSERT_TRUE(dir_.CreateUniqueTempDir());
    std::string error;
    std::unique_ptr<Site> site = Site::Open(dir_.GetPath(), &error);
    ASSERT_TRUE(site) << error;
    Config config;
    config.start_script = AppPageUrl("main.js");
    config.entry_dir = dir_.GetPath();
    config.site = std::move(site);
    config.test = true;
    SetConfig(std::move(config));
    ASSERT_TRUE(base::WriteFile(MainScript(), ""));
    // The plugin of the test: the one the build laid beside the binary. The
    // service loads it by path, as the UI thread does for a path of the
    // config; its module name stays the one it registered.
    base::FilePath exe_dir;
    ASSERT_TRUE(base::PathService::Get(base::DIR_EXE, &exe_dir));
    plugin_path_ = exe_dir.AppendASCII("web0_example.so");
    ASSERT_TRUE(base::PathExists(plugin_path_));
  }

  // Runs `source` as the startup script, to its end.
  ScriptRun RunScript(std::string_view source) {
    EXPECT_TRUE(base::WriteFile(MainScript(), source));
    ScriptRun run;
    base::RunLoop loop;
    Runtime runtime(GetConfig().site.get(), GetConfig().start_script,
                    std::vector<std::string>(),
                    base::BindOnce(&RuntimeTest::OnDone, &run,
                                   loop.QuitClosure()),
                    /*test=*/true, MakeServices());
    testing::internal::CaptureStdout();
    runtime.Start();
    loop.Run();
    run.out = testing::internal::GetCapturedStdout();
    // A load the test held back names the runtime in its callback: it comes
    // back before the runtime stops, and the task it posted runs here.
    for (LoadPluginCallback& done : held_li_) {
      std::move(done).Run(PluginLoadResult{});
    }
    held_li_.clear();
    base::RunLoop().RunUntilIdle();
    runtime.Stop();
    return run;
  }

 private:
  base::FilePath MainScript() const {
    return dir_.GetPath().AppendASCII("main.js");
  }

  static void OnDone(ScriptRun* run,
                     base::OnceClosure quit,
                     bool ok,
                     std::string error) {
    run->ok = ok;
    run->error = std::move(error);
    std::move(quit).Run();
  }

  HostServices MakeServices() {
    HostServices services;
    std::vector<LoadPluginCallback>* held = &held_li_;
    const bool* hold = &hold_load_;
    const base::FilePath* path = &plugin_path_;
    services.load_plugin = base::BindRepeating(
        [](std::vector<LoadPluginCallback>* held, const bool* hold,
           const base::FilePath* path, const std::vector<std::string>& name_li,
           LoadPluginCallback done) {
          if (*hold) {
            held->push_back(std::move(done));
            return;
          }
          // The UI thread of the client does the same, on its own thread
          // (1606): a plugin that is missing is logged and skipped, and the
          // call still finishes. The plugin of the test is the one beside the
          // binary, by path.
          std::vector<std::string> path_li;
          path_li.reserve(name_li.size());
          for (const std::string& name : name_li) {
            path_li.push_back(name == "example" ? path->value() : name);
          }
          PluginHost::Get().Load(path_li, GetConfig().entry_dir);
          std::move(done).Run(PluginLoadResult{});
        },
        held, hold, path);
    return services;
  }

 protected:
  // The loads the script asked for, where the test holds them back.
  std::vector<LoadPluginCallback> held_li_;
  bool hold_load_ = false;
  base::FilePath plugin_path_;

 private:
  base::test::TaskEnvironment env_{
      base::test::TaskEnvironment::MainThreadType::IO};
  base::ScopedTempDir dir_;
  static V8Env* v8_env_;
};

V8Env* RuntimeTest::v8_env_ = nullptr;

TEST_F(RuntimeTest, PluginModuleBindsTheFunctionsOfThePlugin) {
  const int contexts_before = PluginHost::ContextCount();
  const ScriptRun run = RunScript(R"(
import { loadPlugin } from 'web0:app'
await loadPlugin(['example'])
const m = await import('web0:example')
console.log('NAMES', Object.keys(m).join(','))
console.log('ADD', m.add(2, 3), m.greet('web0'))
console.log('LATER', await m.later(7))
)");
  ASSERT_TRUE(run.ok) << run.error;
  // The exports are the functions of the plugin the module may name, and no
  // method of a resource type: the page module writes the same list (1609).
  EXPECT_NE(run.out.find("host: NAMES add,fill,greet,later"),
            std::string::npos)
      << run.out;
  EXPECT_NE(run.out.find("host: ADD 5 hello, web0"), std::string::npos)
      << run.out;
  EXPECT_NE(run.out.find("host: LATER 7"), std::string::npos) << run.out;
  // The stop of the runtime let the context of the plugins go: no caller of
  // the service is left, and no call of one waits.
  EXPECT_EQ(contexts_before, PluginHost::ContextCount());
  EXPECT_EQ(0u, HostService::Get().CallCount());
}

TEST_F(RuntimeTest, APluginNoLoadNamedIsNoModule) {
  const ScriptRun run = RunScript("await import('web0:example')");
  EXPECT_FALSE(run.ok);
  EXPECT_NE(run.error.find("did not load the plugin example"),
            std::string::npos)
      << run.error;
}

TEST_F(RuntimeTest, AnImportWhileLoadPluginRunsFails) {
  hold_load_ = true;
  const ScriptRun run = RunScript(R"(
import { loadPlugin } from 'web0:app'
loadPlugin(['example'])
await import('web0:example')
)");
  EXPECT_FALSE(run.ok);
  EXPECT_NE(run.error.find("the plugins are loading still: example"),
            std::string::npos)
      << run.error;
}

TEST_F(RuntimeTest, LoadPluginAfterAPluginImportFails) {
  const int contexts_before = PluginHost::ContextCount();
  const ScriptRun run = RunScript(R"(
import { loadPlugin } from 'web0:app'
await loadPlugin(['example'])
await import('web0:example')
loadPlugin(['example'])
)");
  EXPECT_FALSE(run.ok);
  // The table of the plugins is frozen once a module bound a function of it:
  // a load after it is a StateError, never a table that moves under the
  // functions that are there (1609).
  EXPECT_NE(run.error.find("a plugin module is imported already"),
            std::string::npos)
      << run.error;
  EXPECT_EQ(contexts_before, PluginHost::ContextCount());
}

// The timers of the runtime (1808): one table by the id the script holds, and
// the races a timeout and an interval may lose.

TEST_F(RuntimeTest, ATimeoutFiresOnceWithItsArguments) {
  const ScriptRun run = RunScript(R"(
let fired = 0
await new Promise((done) => {
  setTimeout((a, b) => {
    ++fired
    console.log('SUM', a + b)
    done()
  }, 0, 2, 3)
})
await new Promise((done) => setTimeout(done, 20))
console.log('FIRED', fired)
)");
  ASSERT_TRUE(run.ok) << run.error;
  EXPECT_NE(run.out.find("host: SUM 5"), std::string::npos) << run.out;
  // A one-shot fires once: the second turn finds no timer of the id.
  EXPECT_NE(run.out.find("host: FIRED 1"), std::string::npos) << run.out;
}

TEST_F(RuntimeTest, ATimeoutClearedBeforeItFiresDoesNothing) {
  const ScriptRun run = RunScript(R"(
let fired = false
const id = setTimeout(() => { fired = true }, 0)
clearTimeout(id)
let other = false
const kept = setTimeout(() => { other = true }, 0)
// The kind is part of the id: an interval clear names no timeout.
clearInterval(kept)
await new Promise((done) => setTimeout(done, 20))
console.log('CLEARED', fired, other)
)");
  ASSERT_TRUE(run.ok) << run.error;
  EXPECT_NE(run.out.find("host: CLEARED false true"), std::string::npos)
      << run.out;
}

TEST_F(RuntimeTest, ATimerMadeInACallbackFires) {
  const ScriptRun run = RunScript(R"(
const order = []
await new Promise((done) => {
  setTimeout(() => {
    order.push(1)
    setTimeout(() => {
      order.push(2)
      done()
    }, 0)
  }, 0)
})
console.log('NESTED', order.join(','))
)");
  ASSERT_TRUE(run.ok) << run.error;
  // The callback makes a timer while its own entry is on the stack: the table
  // it lands in is the one the fire reads.
  EXPECT_NE(run.out.find("host: NESTED 1,2"), std::string::npos) << run.out;
}

TEST_F(RuntimeTest, AnIntervalClearedUnderItsOwnCallbackStops) {
  const ScriptRun run = RunScript(R"(
let count = 0
await new Promise((done) => {
  const id = setInterval(() => {
    if (++count === 3) {
      clearInterval(id)
      done()
    }
  }, 1)
})
await new Promise((done) => setTimeout(done, 20))
console.log('INTERVAL', count)
)");
  ASSERT_TRUE(run.ok) << run.error;
  // An interval that clearInterval names under its own callback is let go
  // after the callback, not under it.
  EXPECT_NE(run.out.find("host: INTERVAL 3"), std::string::npos) << run.out;
}

}  // namespace
}  // namespace host
}  // namespace web0
