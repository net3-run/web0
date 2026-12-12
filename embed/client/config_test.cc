// The command line of the client: the entry and the switches it names. The
// tests cover a switch whose value reads like another argument, repeated
// switches, a switch with no value, and the empty argument the value search
// used to take for the value of a switch that has none (0209).

#include "web0/client/app_url.h"
#include "web0/client/config.h"

#include <string>
#include <string_view>
#include <vector>

#include "base/command_line.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/files/scoped_temp_dir.h"
#include "testing/gtest/include/gtest/gtest.h"

namespace web0 {
namespace {

class ConfigTest : public testing::Test {
 protected:
  void SetUp() override { ASSERT_TRUE(dir_.CreateUniqueTempDir()); }

  // A startup script of the test's directory.
  base::FilePath Script(std::string_view name) {
    const base::FilePath path = dir_.GetPath().AppendASCII(name);
    EXPECT_TRUE(base::WriteFile(path, ""));
    return path;
  }

  // The config of a command line that begins with the name of the program.
  Config Load(std::vector<std::string> arg_li) {
    std::vector<std::string> argv{"web0"};
    argv.insert(argv.end(), arg_li.begin(), arg_li.end());
    std::vector<const char*> raw;
    raw.reserve(argv.size());
    for (const std::string& arg : argv) {
      raw.push_back(arg.c_str());
    }
    SetArgv(static_cast<int>(raw.size()), raw.data());
    const base::CommandLine command_line(argv);
    return LoadConfig(command_line);
  }

  base::ScopedTempDir dir_;
};

TEST_F(ConfigTest, AnEmptyArgumentIsNotTheValueOfASwitch) {
  // `--test` has no value, and the empty argument is not one.
  const Config config = Load({"", "--test"});
  EXPECT_EQ(config.error,
            "`--test` wants a startup script; `` is not a startup script");
}

TEST_F(ConfigTest, TheTestSwitchComesBeforeTheStartupScript) {
  const base::FilePath script = Script("main.js");
  const Config config = Load({"--test", script.AsUTF8Unsafe()});
  EXPECT_TRUE(config.error.empty());
  EXPECT_TRUE(config.test);
  EXPECT_EQ(config.start_script.spec(), "app://localhost/main.js");
  EXPECT_TRUE(config.arg_li.empty());
}

TEST_F(ConfigTest, TheLastOfRepeatedSwitchesCounts) {
  const base::FilePath first = Script("first.js");
  const base::FilePath second = Script("second.js");
  const Config config =
      Load({"--test=" + first.AsUTF8Unsafe(), "--test", second.AsUTF8Unsafe()});
  EXPECT_TRUE(config.error.empty());
  EXPECT_TRUE(config.test);
  EXPECT_EQ(config.start_script.spec(), "app://localhost/second.js");
  // Both values were written for the switch, and neither is an argument.
  EXPECT_TRUE(config.arg_li.empty());
}

TEST_F(ConfigTest, TheWindowSwitchesOfTheClientAreGone) {
  const base::FilePath script = Script("main.js");
  // The three names change no default of a window. `--window-size=640,480`
  // is a switch of //base with a value, and the script stays the entry.
  const Config config = Load({"--window-size=640,480", "--frameless",
                              "--fullscreen", script.AsUTF8Unsafe()});
  EXPECT_TRUE(config.error.empty());
  EXPECT_EQ(config.start_script.spec(), "app://localhost/main.js");
  EXPECT_EQ(config.window.size.width(), kWindowWidth);
  EXPECT_EQ(config.window.size.height(), kWindowHeight);
  EXPECT_FALSE(config.window.frameless);
  EXPECT_FALSE(config.window.fullscreen);
  // Written with a space, `640,480` is a positional argument of //base on its
  // own: the client takes no argument off the entry search for it.
  const Config spaced = Load({"--window-size", script.AsUTF8Unsafe()});
  EXPECT_TRUE(spaced.error.empty());
  EXPECT_EQ(spaced.start_script.spec(), "app://localhost/main.js");
  EXPECT_TRUE(spaced.arg_li.empty());
}

TEST_F(ConfigTest, ATestSwitchWithoutAValueWantsAScript) {
  const base::FilePath script = Script("main.js");
  // `--test` wants a script: the next switch is no value.
  const Config tested = Load({"--test", "--frameless", script.AsUTF8Unsafe()});
  EXPECT_EQ(tested.error, "`--test` wants a startup script");
  EXPECT_FALSE(tested.test);
  EXPECT_EQ(tested.start_script.spec(), "app://localhost/main.js");
  EXPECT_FALSE(tested.window.frameless);
}

TEST_F(ConfigTest, AValueThatReadsLikeAnArgumentTakesItsOwnPlace) {
  const base::FilePath script = Script("same.js");
  const std::string text = script.AsUTF8Unsafe();
  const Config config = Load({text, "tail", "--test", text});
  EXPECT_TRUE(config.error.empty());
  EXPECT_TRUE(config.test);
  EXPECT_EQ(config.start_script.spec(), "app://localhost/same.js");
  // The argument that reads like the value stays; the value goes.
  ASSERT_EQ(config.arg_li.size(), 2u);
  EXPECT_EQ(config.arg_li[0], text);
  EXPECT_EQ(config.arg_li[1], "tail");
}

// The URL of a page of the app (1307 item 19): the path under the origin of
// the site, and the query and the fragment the caller wrote with it.
TEST(AppPageUrl, APathOfTheSiteKeepsItsQueryAndItsFragment) {
  EXPECT_EQ(AppPageUrl("").spec(), "app://localhost/");
  EXPECT_EQ(AppPageUrl("?").spec(), "app://localhost/");
  EXPECT_EQ(AppPageUrl("#").spec(), "app://localhost/");
  EXPECT_EQ(AppPageUrl("index.html").spec(), "app://localhost/index.html");
  EXPECT_EQ(AppPageUrl("/a?x=1").spec(), "app://localhost/a?x=1");
  EXPECT_EQ(AppPageUrl("/a#f").spec(), "app://localhost/a#f");
  EXPECT_EQ(AppPageUrl("/a?x=1#f").spec(), "app://localhost/a?x=1#f");
  // A URL with a scheme is what it is.
  EXPECT_EQ(AppPageUrl("https://example.com/a?x=1").spec(),
            "https://example.com/a?x=1");
}

// The content size inside the range of the window (1307 items 15 and 43).
TEST(WindowSizeTest, TheSizeLandsInsideTheRangeOfTheWindow) {
  // The test target links no printer of gfx::Size: the sides are compared as
  // they are.
  const auto same = [](const gfx::Size& size, int width, int height) {
    return size.width() == width && size.height() == height;
  };
  // A size between the least and the most is kept.
  EXPECT_TRUE(same(
      ClampWindowSize(gfx::Size(800, 600), gfx::Size(200, 100),
                      gfx::Size(1000, 900)),
      800, 600));
  // A side below the least, and one above the most, land on the bounds.
  EXPECT_TRUE(same(
      ClampWindowSize(gfx::Size(10, 5000), gfx::Size(200, 100),
                      gfx::Size(1000, 900)),
      200, 900));
  // A least above the most keeps the least: a window below its minimum
  // wrecks the view bindings of its page, so the most gives way.
  EXPECT_TRUE(same(
      ClampWindowSize(gfx::Size(900, 900), gfx::Size(1000, 500),
                      gfx::Size(800, 400)),
      1000, 500));
  // A least above the platform's limit is the limit, and a side of 0 in the
  // most is the limit too.
  EXPECT_TRUE(same(
      ClampWindowSize(gfx::Size(9000, 9000), gfx::Size(20000, 20000),
                      gfx::Size(0, 0)),
      kWindowMaxWidth, kWindowMaxHeight));
  // A negative least is no least.
  EXPECT_TRUE(same(ClampWindowSize(gfx::Size(1, 1), gfx::Size(-5, -5),
                                   gfx::Size(0, 0)),
                   1, 1));
  // A size above the platform's limit lands on it.
  EXPECT_TRUE(same(ClampWindowSize(gfx::Size(20000, 20000), gfx::Size(1, 1),
                                   gfx::Size(0, 0)),
                   kWindowMaxWidth, kWindowMaxHeight));
}

}  // namespace
}  // namespace web0
