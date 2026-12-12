// The command line of the client: the entry and the switches it names. The
// tests cover a switch whose value reads like another argument, repeated
// switches, a switch with no value, and the empty argument the value search
// used to take for the value of a switch that has none (0209).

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
  // `--window-size` has no value, and the empty argument is not one.
  const Config config = Load({"", "--window-size"});
  EXPECT_EQ(config.error, "`` is not a startup script");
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

TEST_F(ConfigTest, ASwitchWithoutAValueIsNotAnErrorOfTheConfig) {
  // `--window-size` with no value keeps the default.
  const Config sized = Load({"--window-size"});
  EXPECT_EQ(sized.window.size.width(), kWindowWidth);
  EXPECT_EQ(sized.window.size.height(), kWindowHeight);
  // `--test`, on the other hand, wants a script: the next switch is no value.
  const base::FilePath script = Script("main.js");
  const Config tested = Load({"--test", "--fullscreen", script.AsUTF8Unsafe()});
  EXPECT_TRUE(tested.window.fullscreen);
  EXPECT_FALSE(tested.test);
  EXPECT_EQ(tested.error, "`--test` wants a startup script");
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

}  // namespace
}  // namespace web0
