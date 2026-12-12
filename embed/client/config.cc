#include "web0/client/config.h"

#include <stddef.h>

#include <atomic>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "base/command_line.h"
#include "base/compiler_specific.h"
#include "base/files/file_path.h"
#include "base/files/file_util.h"
#include "base/logging.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/synchronization/lock.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "build/build_config.h"
#include "url/gurl.h"
#include "web0/client/site.h"

#if BUILDFLAG(IS_WIN)
#include <windows.h>

#include <shellapi.h>
#endif

namespace web0 {

namespace {

// The origin of the pages of the app: the one rule the config still has.
// The startup script adds more with `allow` of `web0:app` (1602).
constexpr char kAppOrigin[] = "app://localhost";

// The version of the client, in its user agent and in `version` of
// `web0:app` (1603).
constexpr char kClientVersion[] = "0.1.0";

// The config of the process.
Config& Holder() {
  static base::NoDestructor<Config> config;
  return *config;
}

// The lock of the name of the client: the host thread writes it, and the
// other threads read it.
base::Lock& NameLock() {
  static base::NoDestructor<base::Lock> lock;
  return *lock;
}

// The name the pages, the menus and the User-Agent read: `web0` until the
// startup script names the client with `name` of `web0:app`, which the host
// thread sets; the other threads read it.
std::string& NameHolder() {
  static base::NoDestructor<std::string> name("web0");
  return *name;
}

// Whether a window was made: from then on `name` and `loadPlugin` of
// `web0:app` are too late, and the policy is frozen. The flag changes under
// the policy lock, so that a rule and the freeze never cross.
std::atomic<bool>& AnyWindow() {
  static std::atomic<bool> made{false};
  return made;
}

// The rules of `allow` of `web0:app` and the table they compile to. The host
// thread writes; every thread takes a snapshot to read (1602).
base::Lock& PolicyLock() {
  static base::NoDestructor<base::Lock> lock;
  return *lock;
}

std::vector<PolicyRule>& RuleLi() {
  static base::NoDestructor<std::vector<PolicyRule>> rule_li;
  return *rule_li;
}

std::shared_ptr<const Policy>& PolicyHolder() {
  static base::NoDestructor<std::shared_ptr<const Policy>> policy;
  return *policy;
}

// Makes `built` the table every thread reads, with the rules it came from.
// The caller holds the policy lock.
void SwapPolicy(std::unique_ptr<Policy> built,
                std::vector<PolicyRule> rule_li) {
  PolicyHolder() = std::shared_ptr<const Policy>(std::move(built));
  RuleLi() = std::move(rule_li);
}

// Compiles `rule_li` and makes it the table every thread reads.
bool RebuildPolicy(const std::vector<PolicyRule>& rule_li, std::string* error) {
  std::unique_ptr<Policy> built = Policy::Build(rule_li, error);
  if (!built) {
    return false;
  }
  base::AutoLock lock(PolicyLock());
  SwapPolicy(std::move(built), rule_li);
  return true;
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

// Whether the name of an entry is a startup script: the host runtime runs
// `.js` and `.mjs`, and a window opens everything else (1601).
bool IsScriptText(std::string_view name) {
  const size_t end = name.find_first_of("?#");
  const std::string path = base::ToLowerASCII(
      name.substr(0, end == std::string_view::npos ? name.size() : end));
  return path.ends_with(".js") || path.ends_with(".mjs");
}

// The URL of a file of the site: `app://localhost/<name>`.
GURL SiteUrl(const base::FilePath& path) {
  return AppPageUrl(path.BaseName().AsUTF8Unsafe());
}

// The absolute file of an entry that names a path, if it is there.
std::optional<base::FilePath> EntryPath(const std::string& name,
                                        const base::FilePath& dir) {
  base::FilePath path = base::FilePath::FromUTF8Unsafe(name);
  if (!path.IsAbsolute()) {
    path = dir.Append(path);
  }
  std::optional<base::FilePath> absolute =
      base::MakeAbsoluteFilePathNoResolveSymbolicLinks(path);
  if (!absolute || !base::PathExists(*absolute)) {
    return std::nullopt;
  }
  return absolute;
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

// The length of the switch prefix of `text`, 0 where it names no switch: the
// rule of `base::CommandLine`, which reads the same command line.
size_t SwitchPrefixLen(std::string_view text) {
#if BUILDFLAG(IS_WIN)
  // Windows takes `/name` too.
  constexpr std::string_view kPrefixLi[] = {"--", "-", "/"};
#else
  constexpr std::string_view kPrefixLi[] = {"--", "-"};
#endif
  for (const std::string_view prefix : kPrefixLi) {
    if (text.starts_with(prefix) && text.size() > prefix.size()) {
      return prefix.size();
    }
  }
  return 0;
}

// The value of the switch `name`, where the command line has it: the one it
// was given with (`--name=value`), else the argument right after it
// (`--name value`), which is taken off `arg_li`. The last occurrence of the
// switch counts, as it does for `base::CommandLine`. Nothing where the
// command line names no such switch; empty where the switch has no value.
std::optional<std::string> TakeSwitch(std::string_view name,
                                      std::vector<std::string>* arg_li) {
  const std::vector<std::string>& argv = Argv();
  std::optional<std::string> value;
  // The positions of the values in `arg_li`, removed after the scan so that
  // a value that reads like another argument takes off only its own place.
  std::vector<size_t> take_li;
  // The position the next positional argument takes in `arg_li`.
  size_t arg_at = 0;
  bool switches = true;
  for (size_t i = 1; i < argv.size(); ++i) {
    const std::string_view arg =
        base::TrimWhitespaceASCII(argv[i], base::TRIM_ALL);
    // After the terminator every argument names no switch; a second
    // terminator is an argument of its own.
    if (switches && arg == "--") {
      switches = false;
      continue;
    }
    const size_t prefix = switches ? SwitchPrefixLen(arg) : 0;
    if (prefix == 0) {
      ++arg_at;
      continue;
    }
    const size_t equals = arg.find('=', prefix);
    const std::string_view key =
        arg.substr(prefix, equals == std::string_view::npos
                               ? std::string_view::npos
                               : equals - prefix);
    if (key != name) {
      continue;
    }
    if (equals != std::string_view::npos) {
      value = std::string(arg.substr(equals + 1));
      continue;
    }
    // A switch with no `=`: the argument right after it is its value where
    // that argument is one, and not the value of another switch.
    const std::string_view next =
        i + 1 < argv.size()
            ? base::TrimWhitespaceASCII(argv[i + 1], base::TRIM_ALL)
            : std::string_view();
    if (i + 1 < argv.size() && next != "--" && SwitchPrefixLen(next) == 0) {
      value = std::string(next);
      take_li.push_back(arg_at);
      ++arg_at;
      ++i;
    } else {
      value = std::string();
    }
  }
  for (auto at = take_li.rbegin(); at != take_li.rend(); ++at) {
    DCHECK_LT(*at, arg_li->size());
    arg_li->erase(arg_li->begin() + *at);
  }
  return value;
}

// The file of the default entry: `main.js` in the working directory, else
// beside the executable. Nothing where neither has one.
std::optional<base::FilePath> DefaultEntry() {
  constexpr char kEntryName[] = "main.js";
  base::FilePath cwd;
  if (base::GetCurrentDirectory(&cwd)) {
    const base::FilePath path = cwd.AppendASCII(kEntryName);
    if (base::PathExists(path)) {
      return base::MakeAbsoluteFilePath(path);
    }
  }
  base::FilePath exe_dir;
  if (base::PathService::Get(base::DIR_EXE, &exe_dir)) {
    const base::FilePath path = exe_dir.AppendASCII(kEntryName);
    if (base::PathExists(path)) {
      return path;
    }
  }
  return std::nullopt;
}

// `path` starts the app: its directory is the site, and what the script
// imports comes from there.
bool TakeScript(const base::FilePath& path, Config* config) {
  std::string why;
  config->site = Site::Open(path.DirName(), &why);
  if (!config->site) {
    Fail(config, "`" + path.AsUTF8Unsafe() + "` has no site: " + why);
    return false;
  }
  config->start_script = SiteUrl(path);
  config->entry_dir = path.DirName();
  return true;
}

}  // namespace

GURL AppPageUrl(const std::string& text) {
  const GURL url(text);
  if (url.is_valid() && url.has_scheme()) {
    return url;
  }
  // A relative path may carry a query and a fragment: the site serves files
  // by path, and the page reads the other two from the URL it was given.
  std::string path = text;
  std::string query;
  std::string ref;
  const size_t mark = path.find_first_of("?#");
  if (mark != std::string::npos) {
    if (path[mark] == '#') {
      ref = path.substr(mark + 1);
    } else {
      const size_t hash = path.find('#', mark);
      if (hash == std::string::npos) {
        query = path.substr(mark + 1);
      } else {
        query = path.substr(mark + 1, hash - mark - 1);
        ref = path.substr(hash + 1);
      }
    }
    path.resize(mark);
  }
  if (path.empty()) {
    path = "/";
  } else if (path.front() != '/') {
    path.insert(0, "/");
  }
  GURL::Replacements replacements;
  replacements.SetPathStr(std::string_view(path));
  if (!query.empty()) {
    replacements.SetQueryStr(std::string_view(query));
  }
  if (!ref.empty()) {
    replacements.SetRefStr(std::string_view(ref));
  }
  return GURL(kAppUrl).ReplaceComponents(replacements);
}

Config LoadConfig(const base::CommandLine& command_line) {
  Config config;

  // The page of the test mode comes with its switch, as `--name=value` or
  // right after it as `--name value`. What is left of the positional
  // arguments is the entry, and what follows a startup script is its own.
  std::vector<std::string> arg_li = ArgLi(command_line);
  const std::optional<std::string> test = TakeSwitch(kSwitchTest, &arg_li);
  if (test && test->empty()) {
    Fail(&config, "`--test` wants a startup script");
  }

  // The config no longer carries rules (0207): the startup script declares
  // them with `allow` of `web0:app` (1602). Until then the app's own origin may
  // import the plugin modules it ships, and no page has a browser permission.
  const std::vector<PolicyRule> rule_li = {{kAppOrigin, {"plugin:*"}}};
  std::string policy_error;
  if (!RebuildPolicy(rule_li, &policy_error)) {
    Fail(&config, policy_error);
  }

  // The command line over the defaults.
  const std::optional<std::string> size =
      TakeSwitch(kSwitchWindowSize, &arg_li);
  if (size && !size->empty()) {
    if (const std::optional<gfx::Size> parsed = SizeOf(*size)) {
      config.window.size = *parsed;
    } else {
      Fail(&config, SizeError("--window-size") + ", written `width,height`");
    }
  }
  config.window.fullscreen = command_line.HasSwitch(kSwitchFullscreen);
  config.window.frameless = command_line.HasSwitch(kSwitchFrameless);

  // The entry: the test's, the first argument, or the default `main.js`.
  std::string entry;
  if (test && !test->empty()) {
    config.test = true;
    entry = *test;
    config.arg_li = std::move(arg_li);
  } else if (!arg_li.empty()) {
    entry = std::move(arg_li.front());
    config.arg_li.assign(arg_li.begin() + 1, arg_li.end());
  } else {
    const std::optional<base::FilePath> path = DefaultEntry();
    if (!path) {
      Fail(&config,
           "no main.js: give the startup script as the first argument");
      return config;
    }
    TakeScript(*path, &config);
    return config;
  }

  if (!IsScriptText(entry)) {
    Fail(&config, "`" + entry + "` is not a startup script");
    return config;
  }
  base::FilePath cwd;
  std::ignore = base::GetCurrentDirectory(&cwd);
  const std::optional<base::FilePath> path = EntryPath(entry, cwd);
  if (!path) {
    Fail(&config, "`" + entry + "` is not a file");
    return config;
  }
  TakeScript(*path, &config);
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

std::string ClientName() {
  base::AutoLock lock(NameLock());
  return NameHolder();
}

void SetClientName(std::string name) {
  base::AutoLock lock(NameLock());
  NameHolder() = std::move(name);
}

std::string AppDir() {
  return GetConfig().entry_dir.AsUTF8Unsafe();
}

std::string ExeDir() {
  base::FilePath dir;
  if (!base::PathService::Get(base::DIR_EXE, &dir)) {
    return std::string();
  }
  return dir.AsUTF8Unsafe();
}

std::string ClientVersion() {
  return kClientVersion;
}

bool HasWindow() {
  return AnyWindow().load();
}

void MarkWindowCreated() {
  // The policy freezes with the first window: `allow` is for before it.
  base::AutoLock lock(PolicyLock());
  AnyWindow().store(true);
}

std::shared_ptr<const Policy> PolicySnapshot() {
  base::AutoLock lock(PolicyLock());
  return PolicyHolder();
}

bool AddPolicyRule(const std::string& origin,
                   const std::vector<std::string>& allow_li,
                   std::string* error) {
  // The first look spares the compile; the one under the lock is the one
  // that counts, as the window is marked under the same lock.
  if (HasWindow()) {
    *error = "the first window is there";
    return false;
  }
  std::vector<PolicyRule> rule_li;
  {
    base::AutoLock lock(PolicyLock());
    rule_li = RuleLi();
  }
  rule_li.push_back({origin, allow_li});
  // The table compiles outside the lock: the pages keep reading the old one.
  std::unique_ptr<Policy> built = Policy::Build(rule_li, error);
  if (!built) {
    return false;
  }
  base::AutoLock lock(PolicyLock());
  if (AnyWindow().load()) {
    // A window came while the rule compiled: the table froze with it.
    *error = "the first window is there";
    return false;
  }
  SwapPolicy(std::move(built), std::move(rule_li));
  return true;
}

}  // namespace web0
