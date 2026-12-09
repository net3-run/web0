#include "web0/client/config.h"

#include <stddef.h>

#include <algorithm>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/files/file_util.h"
#include "base/json/json_reader.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/values.h"
#include "build/build_config.h"
#include "net/base/filename_util.h"
#include "url/gurl.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include <shellapi.h>
#endif

namespace web0 {

namespace {

// The config of the process.
Config& Holder() {
  static base::NoDestructor<Config> config;
  return *config;
}

// The command line as the process got it.
std::vector<std::string>& Argv() {
  static base::NoDestructor<std::vector<std::string>> argv;
  return *argv;
}

// What went wrong, kept for the end of the load.
void Fail(Config* config, std::string_view what) {
  if (!config->error.empty()) {
    config->error += "; ";
  }
  config->error.append(what);
}

// What the name of a file comes to: a file, a relative one from `dir`.
GURL FilePage(const std::string& name, const base::FilePath& dir) {
  base::FilePath path = base::FilePath::FromUTF8Unsafe(name);
  if (!path.IsAbsolute()) {
    path = dir.Append(path);
  }
  const std::optional<base::FilePath> absolute =
      base::MakeAbsoluteFilePathNoResolveSymbolicLinks(path);
  return absolute ? net::FilePathToFileURL(*absolute) : GURL();
}

// What the `start` of the config names: a URL as it stands, a path of the
// site where the config has one, else a file relative to the config. A file
// that is not there is a URL all the same: the window says what went wrong.
GURL Page(const std::string& name, const base::FilePath& dir, bool has_site) {
  const GURL url(name);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  if (has_site) {
    // A path of the site, from its root.
    const std::string text = name.starts_with('/') ? name : "/" + name;
    GURL::Replacements path;
    path.SetPathStr(std::string_view(text));
    return GURL(kAppUrl).ReplaceComponents(path);
  }
  return FilePage(name, dir);
}

// The page a positional argument of the command line names (0202): a URL as
// it stands, else a file from the working directory. An invalid URL when the
// argument names neither.
GURL PageOfArgument(const std::string& arg) {
  const GURL url(arg);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  const std::optional<base::FilePath> path =
      base::MakeAbsoluteFilePathNoResolveSymbolicLinks(
          base::FilePath::FromUTF8Unsafe(arg));
  return path ? net::FilePathToFileURL(*path) : GURL();
}

// What a window takes in a size: each side at least what a window takes,
// and at most the most.
bool IsWindowSize(const gfx::Size& size) {
  return size.width() >= kWindowMinWidth && size.height() >= kWindowMinHeight &&
         size.width() <= kWindowMaxWidth && size.height() <= kWindowMaxHeight;
}

// `1024,768` or `1024x768`, each side within what a window takes. Nothing
// where it is neither.
std::optional<gfx::Size> SizeOf(std::string_view text) {
  const size_t at = text.find_first_of(",x");
  int width = 0;
  int height = 0;
  if (at == std::string_view::npos ||
      !base::StringToInt(text.substr(0, at), &width) ||
      !base::StringToInt(text.substr(at + 1), &height)) {
    return std::nullopt;
  }
  const gfx::Size size(width, height);
  if (!IsWindowSize(size)) {
    return std::nullopt;
  }
  return size;
}

// What was wrong with the size asked for.
std::string SizeError(std::string_view what) {
  return "`" + std::string(what) + "` wants each side at least " +
         base::NumberToString(kWindowMinWidth) + " by " +
         base::NumberToString(kWindowMinHeight) + ", and at most " +
         base::NumberToString(kWindowMaxWidth) + " by " +
         base::NumberToString(kWindowMaxHeight);
}

// What the command line spells, as UTF-8: on Windows it spells in UTF-16.
std::string Utf8Of(const base::CommandLine::StringType& text) {
#if BUILDFLAG(IS_WIN)
  return base::WideToUTF8(text);
#else
  return text;
#endif
}

// The arguments of the command line that name no switch, as UTF-8.
std::vector<std::string> ArgLi(const base::CommandLine& command_line) {
  std::vector<std::string> arg_li;
  for (const base::CommandLine::StringType& arg : command_line.GetArgs()) {
    arg_li.push_back(Utf8Of(arg));
  }
  return arg_li;
}

// The value of the switch `name`: the one it was given with (`--name=value`),
// else the argument right after it on the command line (`--name value`),
// which is taken off `arg_li`. Empty when there is none.
std::string TakeSwitch(const base::CommandLine& command_line,
                       std::string_view name,
                       std::vector<std::string>* arg_li) {
  // A value is a path or a size, and a path is not always ASCII.
  std::string value = command_line.GetSwitchValueUTF8(name);
  if (!value.empty()) {
    return value;
  }
  const std::string mark = "--" + std::string(name);
  const std::vector<std::string>& argv = Argv();
  for (size_t i = 1; i + 1 < argv.size(); ++i) {
    // After the terminator every argument names no switch.
    if (argv[i] == "--") {
      break;
    }
    if (argv[i] == mark) {
      value = argv[i + 1];
      break;
    }
  }
  // What stands next is the value only where it is an argument of its own:
  // a switch there is none.
  const auto at = std::find(arg_li->begin(), arg_li->end(), value);
  if (at == arg_li->end()) {
    return std::string();
  }
  arg_li->erase(at);
  return value;
}

// The value of a key as a string, a whole number, or a yes or a no: nothing
// where the key is not there, and `error` where it is there as another type.
template <typename T>
std::optional<T> Take(const base::DictValue& dict,
                      std::string_view key,
                      std::string_view want,
                      Config* config) {
  const base::Value* value = dict.Find(key);
  if (!value) {
    return std::nullopt;
  }
  if constexpr (std::is_same_v<T, int>) {
    if (const std::optional<int> number = value->GetIfInt()) {
      return number;
    }
  } else if constexpr (std::is_same_v<T, bool>) {
    if (const std::optional<bool> flag = value->GetIfBool()) {
      return flag;
    }
  } else {
    if (const std::string* text = value->GetIfString()) {
      return *text;
    }
  }
  Fail(config, "`" + std::string(key) + "` wants " + std::string(want));
  return std::nullopt;
}

// The strings of a key that is a list. Nothing where the key is not there.
std::optional<std::vector<std::string>> TakeTextLi(const base::DictValue& dict,
                                                   std::string_view key,
                                                   Config* config) {
  const base::ListValue* list = dict.FindList(key);
  if (!list) {
    if (dict.Find(key)) {
      Fail(config, "`" + std::string(key) + "` wants a list of strings");
    }
    return std::nullopt;
  }
  std::vector<std::string> text_li;
  for (const base::Value& item : *list) {
    if (const std::string* text = item.GetIfString()) {
      text_li.push_back(*text);
    } else {
      Fail(config, "`" + std::string(key) + "` wants a list of strings");
    }
  }
  return text_li;
}

// The rules of the policy, out of the `policy` of the config, as it writes
// them. What they come to is the engine's to say, at the end of the load.
void TakePolicy(const base::DictValue& root, Config* config) {
  const base::DictValue* policy = root.FindDict("policy");
  if (!policy) {
    if (root.Find("policy")) {
      Fail(config, "`policy` wants an object");
    }
    return;
  }
  const base::ListValue* rule_li = policy->FindList("rule_li");
  if (!rule_li) {
    if (policy->Find("rule_li")) {
      Fail(config, "`policy.rule_li` wants a list");
    }
    return;
  }
  size_t at = 0;
  for (const base::Value& rule : *rule_li) {
    // Rules are counted from one, as the engine counts them.
    const std::string key =
        "`policy.rule_li`, rule " + base::NumberToString(++at);
    // The first rule that is not as it should be ends it: one left out
    // would have the engine count the ones after it wrong.
    const base::DictValue* dict = rule.GetIfDict();
    if (!dict) {
      Fail(config, key + " wants an object");
      return;
    }
    const std::string* origin = dict->FindString("origin");
    if (!origin) {
      Fail(config, key + ": `origin` wants a string");
      return;
    }
    const base::ListValue* allow_li = dict->FindList("allow");
    if (!allow_li) {
      Fail(config, key + ": `allow` wants a list of strings");
      return;
    }
    PolicyRule out;
    for (const base::Value& item : *allow_li) {
      const std::string* name = item.GetIfString();
      if (!name) {
        Fail(config, key + ": `allow` wants a list of strings");
        return;
      }
      out.allow_li.push_back(*name);
    }
    out.origin = *origin;
    config->policy_rule_li.push_back(std::move(out));
  }
}

// How the first windows come up, out of the `window` of the config.
void TakeWindow(const base::DictValue& root, Config* config) {
  const base::DictValue* window = root.FindDict("window");
  if (!window) {
    if (root.Find("window")) {
      Fail(config, "`window` wants an object");
    }
    return;
  }
  NativeWindowOptions& opt = config->window;
  if (const std::optional<int> width =
          Take<int>(*window, "width", "a whole number", config)) {
    opt.size.set_width(*width);
  }
  if (const std::optional<int> height =
          Take<int>(*window, "height", "a whole number", config)) {
    opt.size.set_height(*height);
  }
  if (const std::optional<bool> fullscreen =
          Take<bool>(*window, "fullscreen", "true or false", config)) {
    opt.fullscreen = *fullscreen;
  }
  if (const std::optional<bool> frameless =
          Take<bool>(*window, "frameless", "true or false", config)) {
    opt.frameless = *frameless;
  }
  if (!IsWindowSize(opt.size)) {
    Fail(config, SizeError("window"));
  }
}

// The file of the config into `config`. What goes wrong is its `error`.
void ReadFile(const base::FilePath& path, Config* config) {
  std::string text;
  if (!base::ReadFileToString(path, &text)) {
    Fail(config, "cannot be read");
  } else {
    const std::optional<base::DictValue> root =
        base::JSONReader::ReadDict(text, base::JSON_PARSE_CHROMIUM_EXTENSIONS);
    if (!root) {
      Fail(config, "is not a JSON object");
    } else {
      // A page of the config is relative to the file.
      const base::FilePath dir = path.DirName();
      if (const std::optional<std::string> name =
              Take<std::string>(*root, "name", "a string", config)) {
        if (!name->empty()) {
          config->name = *name;
        }
      }
      // The site of the application, before the page that opens in it: the
      // directory is relative to the file of the config.
      if (const std::optional<std::string> app =
              Take<std::string>(*root, "app", "a string", config)) {
        std::string why;
        config->site =
            Site::Open(dir.Append(base::FilePath::FromUTF8Unsafe(*app)), &why);
        if (!config->site) {
          Fail(config, "`app` is no site: " + why);
        }
      }
      if (const std::optional<std::string> start =
              Take<std::string>(*root, "start", "a string", config)) {
        config->start_li = {Page(*start, dir, config->site != nullptr)};
      } else if (config->site) {
        // The site is what a window opens where the config names no page.
        config->start_li = {GURL(kAppUrl)};
      }
      if (const std::optional<bool> new_window =
              Take<bool>(*root, "new_window", "true or false", config)) {
        config->new_window = *new_window;
      }
      if (const std::optional<std::string> scheme =
              Take<std::string>(*root, "plugin_scheme", "a string", config)) {
        config->plugin_scheme = *scheme;
      }
      if (const std::optional<std::vector<std::string>> plugin_li =
              TakeTextLi(*root, "plugin_li", config)) {
        config->plugin_li = std::move(*plugin_li);
      }
      if (const std::optional<std::vector<std::string>> origin_li =
              TakeTextLi(*root, "origin_li", config)) {
        config->origin_li = std::move(*origin_li);
      }
      TakePolicy(*root, config);
      TakeWindow(*root, config);

      // The rules of the policy, compiled once for the process (0206). A rule
      // that is wrong is a config error like any other, and says its file.
      std::string policy_error;
      config->policy = Policy::Build(config->policy_rule_li, &policy_error);
      if (!config->policy) {
        Fail(config, policy_error);
      }
    }
  }
  if (!config->error.empty()) {
    config->error.insert(0, base::UTF16ToUTF8(path.LossyDisplayName()) + ": ");
  }
}

}  // namespace

Config LoadConfig(const base::CommandLine& command_line) {
  Config config;

  // The file of the config and the page of the test mode come with their
  // switch, as `--name=value` or right after it as `--name value`: what is
  // left of the positional arguments names pages.
  std::vector<std::string> arg_li = ArgLi(command_line);
  const std::string from_switch =
      TakeSwitch(command_line, kSwitchConfig, &arg_li);
  const bool is_test = command_line.HasSwitch(kSwitchTest);
  const std::string test = TakeSwitch(command_line, kSwitchTest, &arg_li);
  if (is_test) {
    config.test = true;
    if (test.empty()) {
      Fail(&config, "`--test` wants a page or a file of a config");
    }
  }
  // A page of the test mode is a file of a config by its name.
  const bool test_is_config = base::ToLowerASCII(test).ends_with(".json");

  // The file of the config: the one the switch names, else the one of the
  // test mode, else the one beside the executable. A page of the test mode
  // opens with no config at all: a test says all it needs on the command
  // line.
  base::FilePath path;
  base::FilePath exe_dir;
  if (!from_switch.empty()) {
    path = base::FilePath::FromUTF8Unsafe(from_switch);
  } else if (is_test) {
    if (test_is_config) {
      path = base::FilePath::FromUTF8Unsafe(test);
    }
  } else if (base::PathService::Get(base::DIR_EXE, &exe_dir) &&
             base::PathExists(exe_dir.Append(kConfigName))) {
    path = exe_dir.Append(kConfigName);
  }
  if (!path.empty()) {
    ReadFile(path, &config);
  }

  // The command line over the file.
  const std::string size = TakeSwitch(command_line, kSwitchWindowSize, &arg_li);
  if (!size.empty()) {
    if (const std::optional<gfx::Size> parsed = SizeOf(size)) {
      config.window.size = *parsed;
    } else {
      Fail(&config, SizeError("--window-size") + ", written `width,height`");
    }
  }
  config.window.fullscreen |= command_line.HasSwitch(kSwitchFullscreen);
  config.window.frameless |= command_line.HasSwitch(kSwitchFrameless);

  // Every positional argument is a page to open, over the start of the
  // config (0202). The page of the test mode is over both.
  base::FilePath cwd;
  std::ignore = base::GetCurrentDirectory(&cwd);
  if (is_test && !test_is_config && !test.empty()) {
    config.start_li = {Page(test, cwd, /*has_site=*/false)};
  } else if (!arg_li.empty()) {
    config.start_li.clear();
    for (const std::string& arg : arg_li) {
      const GURL url = PageOfArgument(arg);
      if (!url.is_valid()) {
        LOG(WARNING) << "web0: the argument names neither a URL nor a file: "
                     << arg;
        continue;
      }
      config.start_li.push_back(url);
    }
  }
  return config;
}

void SetArgv(int argc, const char* const* argv) {
  Argv().clear();
#if BUILDFLAG(IS_WIN)
  // The arguments main() gets are in the code page of the system there. The
  // line of the process is in UTF-16, as //base reads it.
  int count = 0;
  wchar_t** wide_li = ::CommandLineToArgvW(::GetCommandLineW(), &count);
  if (!wide_li) {
    return;
  }
  for (int i = 0; i < count; ++i) {
    Argv().push_back(base::WideToUTF8(wide_li[i]));
  }
  ::LocalFree(wide_li);
#else
  for (int i = 0; i < argc; ++i) {
    // SAFETY: main() gives the arguments of the process, `argc` of them.
    Argv().push_back(UNSAFE_BUFFERS(argv[i]));
  }
#endif
}

void SetConfig(Config config) {
  Holder() = std::move(config);
}

const Config& GetConfig() {
  return Holder();
}

}  // namespace web0
