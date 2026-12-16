#include "web0/client/host/module_cache.h"

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <iterator>
#include <string>
#include <utility>

#include "absl/strings/str_cat.h"
#include "base/compiler_specific.h"
#include "base/files/file.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/logging.h"
#include "base/strings/string_number_conversions.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/task_traits.h"
#include "base/task/thread_pool.h"
#include "base/time/time.h"

namespace web0::host {

namespace {

// One entry as it goes on disk:
//   magic 4 | format 4 | tag 4 | key length 4 | build key | source 20 |
//   payload length 4 | payload
constexpr uint8_t kMagic[4] = {'W', '0', 'M', 'C'};
constexpr uint32_t kFormat = 1;

constexpr size_t kMagicAt = 0;
constexpr size_t kFormatAt = kMagicAt + sizeof(kMagic);
constexpr size_t kTagAt = kFormatAt + 4;
constexpr size_t kKeyLenAt = kTagAt + 4;
// The key is the only field of no fixed length: the source and the payload
// length follow it.
constexpr size_t kHeadSize = kKeyLenAt + 4;
constexpr size_t kTailSize = base::kSHA1Length + 4;

// The most a header may take: the longest build key is the name and the
// version of the client, never more.
constexpr size_t kMaxBuildKey = 4096;
constexpr size_t kMaxHeaderSize = kHeadSize + kMaxBuildKey + kTailSize;

// The cleanup of one pass: entries older than this go, at most this many; a
// temporary of a died writer goes after a day.
constexpr base::TimeDelta kCleanAfter = base::Days(30);
constexpr base::TimeDelta kCleanTempAfter = base::Days(1);
constexpr int kCleanLimit = 256;

// The wait of Stop for the writes of the run: a few kilobytes of files, and a
// slow disk is the only reason to reach it.
constexpr base::TimeDelta kDrainBudget = base::Milliseconds(250);

void PutU32(std::vector<uint8_t>* bytes, uint32_t value) {
  bytes->push_back(static_cast<uint8_t>(value));
  bytes->push_back(static_cast<uint8_t>(value >> 8));
  bytes->push_back(static_cast<uint8_t>(value >> 16));
  bytes->push_back(static_cast<uint8_t>(value >> 24));
}

uint32_t ReadU32(base::span<const uint8_t> bytes, size_t at) {
  return static_cast<uint32_t>(bytes[at]) |
         (static_cast<uint32_t>(bytes[at + 1]) << 8) |
         (static_cast<uint32_t>(bytes[at + 2]) << 16) |
         (static_cast<uint32_t>(bytes[at + 3]) << 24);
}

// The header of one entry, with room for the payload appended after it.
std::vector<uint8_t> Header(const base::SHA1Digest& source,
                            size_t length,
                            uint32_t tag,
                            std::string_view build_key) {
  std::vector<uint8_t> bytes;
  bytes.reserve(kHeadSize + build_key.size() + kTailSize + length);
  bytes.insert(bytes.end(), std::begin(kMagic), std::end(kMagic));
  PutU32(&bytes, kFormat);
  PutU32(&bytes, tag);
  PutU32(&bytes, static_cast<uint32_t>(build_key.size()));
  bytes.insert(bytes.end(), build_key.begin(), build_key.end());
  bytes.insert(bytes.end(), source.begin(), source.end());
  PutU32(&bytes, static_cast<uint32_t>(length));
  return bytes;
}

}  // namespace

// The writes of the cache on the pool, and the event that says none is left.
// The tasks hold it, so one that outlives the cache still has its state.
struct ModuleCache::WriteState {
  std::atomic<int> pending{0};
  base::WaitableEvent done{base::WaitableEvent::ResetPolicy::MANUAL,
                           base::WaitableEvent::InitialState::SIGNALED};
};

// static
base::SHA1Digest ModuleCache::DigestOf(base::span<const uint8_t> source) {
  return base::SHA1Hash(source);
}

// static
std::vector<uint8_t> ModuleCache::Encode(const File& file,
                                         uint32_t tag,
                                         std::string_view build_key) {
  std::vector<uint8_t> bytes =
      Header(file.source, file.payload.size(), tag, build_key);
  bytes.insert(bytes.end(), file.payload.begin(), file.payload.end());
  return bytes;
}

// static
std::optional<ModuleCache::Layout> ModuleCache::Parse(
    base::span<const uint8_t> bytes,
    uint32_t tag,
    std::string_view build_key) {
  if (bytes.size() < kHeadSize) {
    return std::nullopt;
  }
  if (bytes.first(sizeof(kMagic)) != base::span(kMagic) ||
      ReadU32(bytes, kFormatAt) != kFormat || ReadU32(bytes, kTagAt) != tag) {
    return std::nullopt;
  }
  const uint32_t key_len = ReadU32(bytes, kKeyLenAt);
  const size_t tail = kHeadSize + key_len;
  const base::span<const uint8_t> key = base::as_byte_span(build_key);
  if (key_len != key.size() || bytes.size() < tail + kTailSize ||
      bytes.subspan(kHeadSize, key.size()) != key) {
    return std::nullopt;
  }
  Layout layout;
  std::copy_n(bytes.begin() + tail, base::kSHA1Length, layout.source.begin());
  const uint32_t payload_len = ReadU32(bytes, tail + base::kSHA1Length);
  if (payload_len == 0 || payload_len > kPayloadLimit ||
      bytes.size() - (tail + kTailSize) != payload_len) {
    return std::nullopt;
  }
  layout.payload_at = tail + kTailSize;
  layout.payload_len = payload_len;
  return layout;
}

// static
std::optional<ModuleCache::File> ModuleCache::Decode(
    base::span<const uint8_t> bytes,
    uint32_t tag,
    std::string_view build_key) {
  const std::optional<Layout> layout = Parse(bytes, tag, build_key);
  if (!layout) {
    return std::nullopt;
  }
  File file;
  file.source = layout->source;
  file.payload.assign(bytes.begin() + layout->payload_at, bytes.end());
  return file;
}

// static
base::FilePath ModuleCache::PathOf(const base::FilePath& dir,
                                   const base::SHA1Digest& source,
                                   uint32_t tag,
                                   std::string_view build_key) {
  const base::SHA1Digest key = base::SHA1Hash(base::as_byte_span(build_key));
  return dir.AppendASCII(
      absl::StrCat(base::HexEncodeLower(base::as_byte_span(source)), "-",
                   absl::Hex(tag, absl::kZeroPad8), "-",
                   base::HexEncodeLower(base::as_byte_span(key)), ".bin"));
}

// static
void ModuleCache::WriteEntry(const base::FilePath& path,
                             std::vector<uint8_t> bytes) {
  // The write goes through a temporary of the same directory with the `.tmp`
  // suffix: a writer that dies leaves a name the cleanup sweeps, and the
  // rename is the one step that makes the entry visible.
  base::FilePath temp;
  if (!base::CreateTemporaryFileInDir(path.DirName(), &temp)) {
    VLOG(1) << "module cache: no temporary file under " << path.DirName();
    return;
  }
  const base::FilePath staged(temp.value() + FILE_PATH_LITERAL(".tmp"));
  if (!base::ReplaceFile(temp, staged, nullptr)) {
    VLOG(1) << "module cache: cannot stage " << staged;
    base::DeleteFile(temp);
    return;
  }
  if (!base::WriteFile(staged, base::as_byte_span(bytes)) ||
      !base::ReplaceFile(staged, path, nullptr)) {
    VLOG(1) << "module cache: cannot write " << path;
    base::DeleteFile(staged);
  }
}

// static
void ModuleCache::WriteEntryAndCount(const base::FilePath& path,
                                     std::vector<uint8_t> bytes,
                                     std::shared_ptr<WriteState> state) {
  WriteEntry(path, std::move(bytes));
  if (state->pending.fetch_sub(1) == 1) {
    state->done.Signal();
  }
}

void ModuleCache::Drain() {
  // The event is signaled while no write is in flight: a run that wrote
  // nothing does not wait at all.
  if (!write_state_->done.TimedWait(kDrainBudget)) {
    VLOG(1) << "module cache: the writes of the run did not finish in time";
  }
}

// static
void ModuleCache::Clean(const base::FilePath& dir) {
  // The entries no build read for a month, by access time, and the
  // temporaries of a writer that died, by the time it made them.
  const auto clean_pattern = [dir](const base::FilePath::StringType& pattern,
                                   base::TimeDelta after, bool by_access) {
    const base::Time cutoff = base::Time::Now() - after;
    int cleaned = 0;
    base::FileEnumerator files(dir, false, base::FileEnumerator::FILES,
                               pattern);
    for (base::FilePath path = files.Next(); !path.empty();
         path = files.Next()) {
      if (cleaned == kCleanLimit) {
        return;
      }
      base::File::Info info;
      if (!base::GetFileInfo(path, &info)) {
        continue;
      }
      const base::Time at = by_access ? info.last_accessed : info.last_modified;
      if (at > cutoff) {
        continue;
      }
      if (base::DeleteFile(path)) {
        ++cleaned;
      }
    }
  };
  clean_pattern(FILE_PATH_LITERAL("*.bin"), kCleanAfter, /*by_access=*/true);
  clean_pattern(FILE_PATH_LITERAL("*.tmp"), kCleanTempAfter,
                /*by_access=*/false);
}

ModuleCache::ModuleCache(base::FilePath dir, std::string build_key)
    : dir_(std::move(dir)),
      build_key_(std::move(build_key)),
      tag_(v8::ScriptCompiler::CachedDataVersionTag()),
      write_state_(std::make_shared<WriteState>()) {
  // The first use of the cache of the process sweeps what no build read for
  // a month, off the thread that starts the script. A shutdown drops the
  // sweep; the next start runs it again.
  base::ThreadPool::PostTask(FROM_HERE,
                             {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
                              base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
                             base::BindOnce(&ModuleCache::Clean, dir_));
}

base::FilePath ModuleCache::PathOf(const base::SHA1Digest& source) const {
  return PathOf(dir_, source, tag_, build_key_);
}

std::unique_ptr<v8::ScriptCompiler::CachedData> ModuleCache::Take(
    v8::Isolate* isolate,
    const base::SHA1Digest& source) {
  std::string raw;
  if (!base::ReadFileToStringWithMaxSize(PathOf(source), &raw,
                                         kPayloadLimit + kMaxHeaderSize)) {
    ++miss_;
    return nullptr;
  }
  const base::span<const uint8_t> bytes = base::as_byte_span(raw);
  const std::optional<Layout> layout = Parse(bytes, tag_, build_key_);
  if (!layout || layout->source != source) {
    ++miss_;
    return nullptr;
  }
  const base::span<const uint8_t> payload =
      bytes.subspan(layout->payload_at, layout->payload_len);
  // The payload is copied once, into the buffer CachedData owns: `new[]` gives
  // it the alignment V8 reads in place with. The check of V8 runs on that
  // copy; a header alone is no proof, and an unaligned view would make V8
  // copy the payload itself before it checks it.
  uint8_t* buffer = new uint8_t[payload.size()];
  UNSAFE_BUFFERS(base::span<uint8_t>(buffer, payload.size())
                     .copy_from_nonoverlapping(payload));
  std::unique_ptr<v8::ScriptCompiler::CachedData> cached =
      std::make_unique<v8::ScriptCompiler::CachedData>(
          buffer, static_cast<int>(payload.size()),
          v8::ScriptCompiler::CachedData::BufferOwned);
  if (cached->CompatibilityCheck(isolate) !=
      v8::ScriptCompiler::CachedData::kSuccess) {
    ++miss_;
    return nullptr;
  }
  ++hit_;
  return cached;
}

void ModuleCache::Put(const base::SHA1Digest& source,
                      v8::Local<v8::UnboundModuleScript> script) {
  if (closed_) {
    return;
  }
  // The directory is made once, before the first write: a failure skips the
  // writes of this runtime.
  if (!dir_checked_) {
    dir_checked_ = true;
    dir_ready_ = base::CreateDirectory(dir_);
    if (!dir_ready_) {
      VLOG(1) << "module cache: cannot make " << dir_;
    }
  }
  if (!dir_ready_) {
    return;
  }
  std::unique_ptr<v8::ScriptCompiler::CachedData> data(
      v8::ScriptCompiler::CreateCodeCache(script));
  if (!data) {
    VLOG(1) << "module cache: the module of "
            << base::HexEncodeLower(base::as_byte_span(source))
            << " does not serialize";
    return;
  }
  const size_t length = static_cast<size_t>(data->length);
  if (length > kPayloadLimit) {
    return;
  }
  std::vector<uint8_t> bytes = Header(source, length, tag_, build_key_);
  UNSAFE_BUFFERS(bytes.insert(bytes.end(), data->data, data->data + length));
  ++written_;
  // A shutdown may drop a write before it starts; the `.tmp` of a process
  // that died mid-write is swept by Clean on a later start. Stop waits on the
  // count for a moment, so a run that ends at once still leaves its entries.
  write_state_->pending.fetch_add(1);
  write_state_->done.Reset();
  base::ThreadPool::PostTask(
      FROM_HERE,
      {base::MayBlock(), base::TaskPriority::BEST_EFFORT,
       base::TaskShutdownBehavior::SKIP_ON_SHUTDOWN},
      base::BindOnce(&ModuleCache::WriteEntryAndCount, PathOf(source),
                     std::move(bytes), write_state_));
}

ModuleCache::~ModuleCache() = default;

std::string ModuleCache::Summary() const {
  return absl::StrCat("module cache: hit ", hit_, ", miss ", miss_,
                      ", rejected ", rejected_, ", written ", written_);
}

}  // namespace web0::host
