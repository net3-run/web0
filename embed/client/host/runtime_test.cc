// Copyright 2026 The web0 Authors. All rights reserved.
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

// The plugin modules of the startup script (1609): `loadPlugin` names the
// plugins of the process, a module import binds their functions to the
// context of the script, a name that was not loaded is no module, the table
// of the plugins does not move after the first module, and the end of the
// runtime unregisters the context of the plugins. The code cache of the
// modules of the site (1901): one entry per source, written by a run and read
// by the run after it.
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "base/base_paths.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/path_service.h"
#include "base/run_loop.h"
#include "base/task/sequenced_task_runner.h"
#include "base/task/thread_pool/thread_pool_instance.h"
#include "base/test/task_environment.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "url/url_util.h"
#include "v8/include/v8-script.h"
#include "web0/client/app_url.h"
#include "web0/client/config.h"
#include "web0/client/host/host_services.h"
#include "web0/client/lifecycle.h"
#include "web0/client/host/module_cache.h"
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
    // The runtime caches the code of the modules of the site under the cache
    // directory of the user (1901): the test keeps its entries in the
    // directory of the fixture, which it deletes with the test.
    ASSERT_TRUE(base::PathService::Override(
        base::DIR_CACHE, dir_.GetPath().AppendASCII("cache")));
    // The kinds of the OS directories `dir` names (2006) read the same
    // overrides: the test names the data and the temp domain of the fixture,
    // so the paths it answers are the ones of this test alone.
    ASSERT_TRUE(base::PathService::Override(
        base::DIR_TEMP, dir_.GetPath().AppendASCII("temp")));
    ASSERT_TRUE(base::PathService::Override(
        base::DIR_APP_DATA, dir_.GetPath().AppendASCII("appdata")));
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

  void TearDown() override {
    // A write of the cache goes through the pool: no task of a test may still
    // run after the directory of its fixture is gone.
    base::ThreadPoolInstance::Get()->FlushForTesting();
  }

  // Runs `source` as the startup script, to its end.
  ScriptRun RunScript(std::string_view source) {
    WriteMainScript(source);
    return RunCurrent();
  }

  // Writes `source` as `main.js` without a run: the entry of a run is read by
  // the run after it.
  void WriteMainScript(std::string_view source) {
    EXPECT_TRUE(base::WriteFile(MainScript(), source));
  }

  // Writes one file of the site beside `main.js`.
  void WriteSiteFile(std::string_view name, std::string_view bytes) {
    EXPECT_TRUE(base::WriteFile(dir_.GetPath().AppendASCII(name), bytes));
  }

  // Runs the `main.js` that is there now: the entry of a run writes the entry
  // of its cache, and the run after it reads that entry.
  ScriptRun RunCurrent() {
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
    // A load the test held back names the runtime in its callback: it comes
    // back before the runtime stops, and the task it posted runs here.
    for (LoadPluginCallback& done : held_li_) {
      std::move(done).Run(PluginLoadResult{});
    }
    held_li_.clear();
    base::RunLoop().RunUntilIdle();
    // The stop says the line of the code cache (1901): it is of the run too.
    runtime.Stop();
    run.out = testing::internal::GetCapturedStdout();
    return run;
  }

  // The entries the cache of the script wrote: `Settle` before reading it, as
  // the writes go through the pool.
  base::FilePath CacheDir() const {
    return dir_.GetPath().AppendASCII("cache").AppendASCII("web0").AppendASCII(
        "host-modules");
  }

  std::vector<base::FilePath> CacheFiles() const {
    std::vector<base::FilePath> path_li;
    base::FileEnumerator files(CacheDir(), false, base::FileEnumerator::FILES);
    for (base::FilePath path = files.Next(); !path.empty();
         path = files.Next()) {
      path_li.push_back(std::move(path));
    }
    return path_li;
  }

  // Waits for the tasks of the pool, as a test that reads a file must.
  void Settle() { base::ThreadPoolInstance::Get()->FlushForTesting(); }

  // The key the runtime names the entries of this build by (1901).
  std::string BuildKey() const { return ClientName() + "/" + ClientVersion(); }

  uint32_t Tag() const { return v8::ScriptCompiler::CachedDataVersionTag(); }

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

// Hands the deep link of the system to the hub from the thread of the test,
// retrying the task until the subscription of the script is there. A
// subscriber can only be there with the sink of the runtime up: `Subscribe`
// answers 0 without one, so the delivery finds the script alive (2006).
void DeliverLinkWhenUp(scoped_refptr<base::SequencedTaskRunner> runner) {
  if (!AppEvents::Get().HasSubscriber(AppEventKind::kOpenUrl)) {
    runner->PostTask(FROM_HERE,
                     base::BindOnce(&DeliverLinkWhenUp, std::move(runner)));
    return;
  }
  AppEventPayload payload;
  payload.kind = AppEventKind::kOpenUrl;
  payload.text = "web0-test://deep/link";
  AppEvents::Get().Deliver(payload);
}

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

// The code cache of the modules of the script (1901): the header of an entry
// on its own, then the cache the runtime writes and reads.

TEST(ModuleCacheTest, AHeaderOfThisBuildComesBack) {
  const std::string source = "main.js";
  ModuleCache::File entry{ModuleCache::DigestOf(base::as_byte_span(source)),
                          {1, 2, 3}};
  const std::vector<uint8_t> bytes = ModuleCache::Encode(entry, 7, "web0/a");
  const std::optional<ModuleCache::File> back =
      ModuleCache::Decode(base::as_byte_span(bytes), 7, "web0/a");
  ASSERT_TRUE(back);
  EXPECT_EQ(entry.source, back->source);
  EXPECT_EQ(entry.payload, back->payload);
}

TEST(ModuleCacheTest, AnEntryOfAnotherBuildIsNoEntry) {
  const std::string source = "main.js";
  const ModuleCache::File entry{
      ModuleCache::DigestOf(base::as_byte_span(source)), {1, 2, 3}};
  const std::vector<uint8_t> bytes = ModuleCache::Encode(entry, 7, "web0/a");
  const base::span<const uint8_t> span = base::as_byte_span(bytes);
  // The tag of another V8, and the key of another build, longer or shorter.
  EXPECT_FALSE(ModuleCache::Decode(span, 8, "web0/a"));
  EXPECT_FALSE(ModuleCache::Decode(span, 7, "web0/b"));
  EXPECT_FALSE(ModuleCache::Decode(span, 7, "web0/a-longer"));
  // The magic and the format of another version.
  std::vector<uint8_t> other = bytes;
  other[0] ^= 0xff;
  EXPECT_FALSE(ModuleCache::Decode(base::as_byte_span(other), 7, "web0/a"));
  other = bytes;
  other[4] ^= 0xff;
  EXPECT_FALSE(ModuleCache::Decode(base::as_byte_span(other), 7, "web0/a"));
  // A file cut in the header, in the key and at the end of the payload.
  for (const size_t cut : {size_t{8}, size_t{20}, bytes.size() - 1}) {
    EXPECT_FALSE(ModuleCache::Decode(span.first(cut), 7, "web0/a")) << cut;
  }
}

TEST(ModuleCacheTest, APayloadPastTheLimitIsNoEntry) {
  const std::string source = "main.js";
  ModuleCache::File entry{ModuleCache::DigestOf(base::as_byte_span(source)),
                          {1, 2, 3}};
  std::vector<uint8_t> bytes = ModuleCache::Encode(entry, 7, "web0/a");
  // The header says a payload past the limit on the three bytes that are
  // there: the limit is what refuses the entry, and the test needs no payload
  // of that size.
  const uint32_t over = static_cast<uint32_t>(ModuleCache::kPayloadLimit) + 1;
  const size_t at = bytes.size() - entry.payload.size() - 4;
  for (size_t byte = 0; byte < 4; ++byte) {
    bytes[at + byte] = static_cast<uint8_t>(over >> (8 * byte));
  }
  EXPECT_FALSE(ModuleCache::Decode(base::as_byte_span(bytes), 7, "web0/a"));
}

TEST(ModuleCacheTest, TwoWritersOfOnePathLeaveOneWholeEntry) {
  base::ScopedTempDir dir;
  ASSERT_TRUE(dir.CreateUniqueTempDir());
  const base::FilePath path = dir.GetPath().AppendASCII("entry.bin");
  const std::vector<uint8_t> first(1 << 20, 1);
  const std::vector<uint8_t> second(1 << 20, 2);
  // Two writers of one key, each through a temporary of the directory and a
  // rename: the file that stays is one of the two, never a mixture.
  std::thread one(&ModuleCache::WriteEntry, path, first);
  std::thread two(&ModuleCache::WriteEntry, path, second);
  one.join();
  two.join();
  std::string raw;
  ASSERT_TRUE(base::ReadFileToString(path, &raw));
  const std::vector<uint8_t> bytes(raw.begin(), raw.end());
  EXPECT_TRUE(bytes == first || bytes == second);
  // No temporary is left behind.
  base::FileEnumerator files(dir.GetPath(), false, base::FileEnumerator::FILES);
  EXPECT_EQ(path, files.Next());
  EXPECT_TRUE(files.Next().empty());
}

TEST_F(RuntimeTest, TheSameSourceReadsItsEntryAgain) {
  const ScriptRun first = RunScript("console.log('CACHED')");
  ASSERT_TRUE(first.ok) << first.error;
  EXPECT_NE(first.out.find("host: CACHED"), std::string::npos) << first.out;
  EXPECT_NE(first.out.find("module cache: hit 0, miss 1, rejected 0, "
                           "written 1"),
            std::string::npos)
      << first.out;
  Settle();
  ASSERT_EQ(1u, CacheFiles().size());
  const ScriptRun second = RunCurrent();
  ASSERT_TRUE(second.ok) << second.error;
  EXPECT_NE(second.out.find("host: CACHED"), std::string::npos) << second.out;
  EXPECT_NE(second.out.find("module cache: hit 1, miss 0, rejected 0, "
                            "written 0"),
            std::string::npos)
      << second.out;
}

TEST_F(RuntimeTest, AStaticImportIsCompiledAndCached) {
  WriteMainScript(R"(
import { v } from './dep.js'
console.log('DEP', v)
)");
  WriteSiteFile("dep.js", "export const v = 7\n");
  const ScriptRun first = RunCurrent();
  ASSERT_TRUE(first.ok) << first.error;
  EXPECT_NE(first.out.find("host: DEP 7"), std::string::npos) << first.out;
  // The import of a file is resolved inside the Resolve callback of V8, and
  // the module it loads takes the same path through the cache as the entry.
  EXPECT_NE(first.out.find("module cache: hit 0, miss 2, rejected 0, "
                           "written 2"),
            std::string::npos)
      << first.out;
  Settle();
  ASSERT_EQ(2u, CacheFiles().size());
  const ScriptRun second = RunCurrent();
  ASSERT_TRUE(second.ok) << second.error;
  EXPECT_NE(second.out.find("host: DEP 7"), std::string::npos) << second.out;
  EXPECT_NE(second.out.find("module cache: hit 2, miss 0, rejected 0, "
                            "written 0"),
            std::string::npos)
      << second.out;
}

TEST_F(RuntimeTest, ABrokenEntryIsNoEntry) {
  const std::string source = "console.log('BROKEN')";
  WriteMainScript(source);
  // The header of this build, and bytes that are no code cache of V8.
  const base::SHA1Digest digest =
      ModuleCache::DigestOf(base::as_byte_span(source));
  const ModuleCache::File entry{digest, std::vector<uint8_t>(64, 0)};
  ASSERT_TRUE(base::CreateDirectory(CacheDir()));
  ASSERT_TRUE(base::WriteFile(
      ModuleCache::PathOf(CacheDir(), digest, Tag(), BuildKey()),
      ModuleCache::Encode(entry, Tag(), BuildKey())));
  const ScriptRun run = RunCurrent();
  ASSERT_TRUE(run.ok) << run.error;
  EXPECT_NE(run.out.find("host: BROKEN"), std::string::npos) << run.out;
  EXPECT_NE(run.out.find("module cache: hit 0, miss 1, rejected 0, written 1"),
            std::string::npos)
      << run.out;
}

TEST_F(RuntimeTest, AnEntryOfAnotherSourceIsNoEntry) {
  const std::string source = "console.log('SAME')";
  ASSERT_TRUE(RunScript(source).ok);
  Settle();
  const std::vector<base::FilePath> path_li = CacheFiles();
  ASSERT_EQ(1u, path_li.size());
  std::string raw;
  ASSERT_TRUE(base::ReadFileToString(path_li[0], &raw));
  const std::optional<ModuleCache::File> entry =
      ModuleCache::Decode(base::as_byte_span(raw), Tag(), BuildKey());
  ASSERT_TRUE(entry);
  // The file of this source, with the header of another one: the payload is
  // whole and V8 would take it, and the digest of the header is what refuses
  // it.
  const base::SHA1Digest digest =
      ModuleCache::DigestOf(base::as_byte_span(source));
  const std::string other_source = "console.log('OTHER')";
  const base::SHA1Digest other =
      ModuleCache::DigestOf(base::as_byte_span(other_source));
  const ModuleCache::File swapped{other, entry->payload};
  ASSERT_TRUE(base::WriteFile(
      ModuleCache::PathOf(CacheDir(), digest, Tag(), BuildKey()),
      ModuleCache::Encode(swapped, Tag(), BuildKey())));
  const ScriptRun run = RunCurrent();
  ASSERT_TRUE(run.ok) << run.error;
  EXPECT_NE(run.out.find("host: SAME"), std::string::npos) << run.out;
  EXPECT_NE(run.out.find("module cache: hit 0, miss 1, rejected 0, written 1"),
            std::string::npos)
      << run.out;
}

TEST_F(RuntimeTest, ACacheOfAnotherSourceIsRejectedAndWrittenAgain) {
  ASSERT_TRUE(RunScript("console.log('A')").ok);
  Settle();
  const std::vector<base::FilePath> path_li = CacheFiles();
  ASSERT_EQ(1u, path_li.size());
  std::string raw;
  ASSERT_TRUE(base::ReadFileToString(path_li[0], &raw));
  const std::optional<ModuleCache::File> before =
      ModuleCache::Decode(base::as_byte_span(raw), Tag(), BuildKey());
  ASSERT_TRUE(before);
  // The source of the next run under a header that names it, with the payload
  // of the source before: the header check of the cache and the check of V8
  // agree on the bytes, and the hash inside them names another source, which
  // is a rejection, not a miss.
  const std::string source = "console.log('B')";
  const base::SHA1Digest digest =
      ModuleCache::DigestOf(base::as_byte_span(source));
  ASSERT_TRUE(base::WriteFile(
      ModuleCache::PathOf(CacheDir(), digest, Tag(), BuildKey()),
      ModuleCache::Encode({digest, before->payload}, Tag(), BuildKey())));

  const ScriptRun run = RunScript(source);
  ASSERT_TRUE(run.ok) << run.error;
  EXPECT_NE(run.out.find("host: B"), std::string::npos) << run.out;
  EXPECT_NE(run.out.find("module cache: hit 1, miss 0, rejected 1, written 1"),
            std::string::npos)
      << run.out;
  Settle();
  std::string rewritten;
  ASSERT_TRUE(base::ReadFileToString(
      ModuleCache::PathOf(CacheDir(), digest, Tag(), BuildKey()), &rewritten));
  const std::optional<ModuleCache::File> after =
      ModuleCache::Decode(base::as_byte_span(rewritten), Tag(), BuildKey());
  ASSERT_TRUE(after);
  EXPECT_NE(before->payload, after->payload);
  // The entry written from the module the compile made is read by the next
  // run, with nothing to rewrite.
  const ScriptRun again = RunCurrent();
  ASSERT_TRUE(again.ok) << again.error;
  EXPECT_NE(again.out.find("module cache: hit 1, miss 0, rejected 0, "
                           "written 0"),
            std::string::npos)
      << again.out;
}

TEST_F(RuntimeTest, NoDirectoryCompilesEveryModule) {
  ASSERT_TRUE(RunScript("console.log('GONE')").ok);
  Settle();
  ASSERT_TRUE(base::DeletePathRecursively(CacheDir()));
  const ScriptRun run = RunCurrent();
  ASSERT_TRUE(run.ok) << run.error;
  EXPECT_NE(run.out.find("host: GONE"), std::string::npos) << run.out;
  EXPECT_NE(run.out.find("module cache: hit 0, miss 1, rejected 0, written 1"),
            std::string::npos)
      << run.out;
}

TEST_F(RuntimeTest, ASyntheticModuleWritesNoFile) {
  const ScriptRun run = RunScript(R"(
import { loadPlugin } from 'web0:app'
console.log('SYNTHETIC', typeof loadPlugin)
)");
  ASSERT_TRUE(run.ok) << run.error;
  Settle();
  // The entry of the site alone: `web0:app` is a synthetic module, and never
  // reaches the compiler of a file.
  EXPECT_EQ(1u, CacheFiles().size());
}

// The directories of the OS application (2006): `dir` joins the domain of
// the OS the kind names with the name of the client, the kinds are numbers
// the module exports, and `app_dir` stays the root of the site.

TEST_F(RuntimeTest, DirComputesTheKindsOfTheOsApplication) {
  base::FilePath app_data, cache, temp;
  ASSERT_TRUE(base::PathService::Get(base::DIR_APP_DATA, &app_data));
  ASSERT_TRUE(base::PathService::Get(base::DIR_CACHE, &cache));
  ASSERT_TRUE(base::PathService::Get(base::DIR_TEMP, &temp));
  const ScriptRun run = RunScript(R"(
import { dir, DATA, CACHE, CONFIG, TEMP, app_dir } from 'web0:app'
console.log('KINDS', DATA, CACHE, CONFIG, TEMP)
console.log('DATA', dir(DATA))
console.log('CONFIG', dir(CONFIG))
console.log('CACHE', dir(CACHE))
console.log('TEMP', dir(TEMP))
console.log('SITE', app_dir)
)");
  ASSERT_TRUE(run.ok) << run.error;
  EXPECT_NE(run.out.find("host: KINDS 0 1 2 3"), std::string::npos) << run.out;
  // The settings share the domain of the data; every kind carries the name
  // of the client, and no directory is created on the way.
  const std::string name = ClientName();
  EXPECT_NE(run.out.find("host: DATA " +
                             app_data.AppendASCII(name).AsUTF8Unsafe()),
            std::string::npos)
      << run.out;
  EXPECT_NE(run.out.find("host: CONFIG " +
                             app_data.AppendASCII(name).AsUTF8Unsafe()),
            std::string::npos)
      << run.out;
  EXPECT_NE(run.out.find("host: CACHE " + cache.AppendASCII(name).AsUTF8Unsafe()),
            std::string::npos)
      << run.out;
  EXPECT_NE(run.out.find("host: TEMP " + temp.AppendASCII(name).AsUTF8Unsafe()),
            std::string::npos)
      << run.out;
  // `app_dir` is the root of the site, never a directory of the OS.
  EXPECT_NE(run.out.find("host: SITE " + GetConfig().entry_dir.AsUTF8Unsafe()),
            std::string::npos)
      << run.out;
  EXPECT_FALSE(base::PathExists(app_data.AppendASCII(name)));
  EXPECT_FALSE(base::PathExists(temp.AppendASCII(name)));
}

TEST_F(RuntimeTest, DirRefusesAKindOutsideTheVocabulary) {
  const ScriptRun run = RunScript(R"(
import { dir } from 'web0:app'
try {
  dir(99)
} catch (err) {
  console.log('REFUSED', err instanceof TypeError)
}
try {
  dir('DATA')
} catch (err) {
  console.log('SHAPE', err instanceof TypeError)
}
)");
  ASSERT_TRUE(run.ok) << run.error;
  EXPECT_NE(run.out.find("host: REFUSED true"), std::string::npos) << run.out;
  EXPECT_NE(run.out.find("host: SHAPE true"), std::string::npos) << run.out;
}

TEST_F(RuntimeTest, OpenUrlDeliversToTheSubscriberOfTheScript) {
  // The link lands while the script awaits it: the task of this thread
  // waits for the subscription, delivers once, and the script answers with
  // the text of the link and ends (2006).
  DeliverLinkWhenUp(base::SequencedTaskRunner::GetCurrentDefault());
  const ScriptRun run = RunScript(R"(
import { on } from 'web0:app'
await new Promise((done) => {
  on('open_url', (url) => {
    console.log('GOT ' + url)
    done()
  })
})
)");
  ASSERT_TRUE(run.ok) << run.error;
  EXPECT_NE(run.out.find("host: GOT web0-test://deep/link"), std::string::npos)
      << run.out;
}

}  // namespace
}  // namespace host
}  // namespace web0
