#ifndef WEB0_CLIENT_HOST_MODULE_CACHE_H_
#define WEB0_CLIENT_HOST_MODULE_CACHE_H_

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "base/containers/span.h"
#include "base/files/file_path.h"
#include "base/hash/sha1.h"
#include "v8/include/v8-script.h"

namespace web0::host {

// The V8 code cache of the modules of the startup script (1901): one `.bin`
// file per source under the cache directory of the user. The entry is named by
// the SHA-1 of the source, the tag of `CachedDataVersionTag` and the SHA-1 of
// the build key, so a build never reads the bytes of another one and the name
// stays a fixed length. Every failure is a miss: the module is compiled from
// the source, and the entry is written again.
//
// Everything but `WriteEntry`, `WriteEntryAndCount` and `Clean` runs on the
// thread of the isolate: the read before a compile, the write after it, the
// wait of Stop and the counters. Those three run on a thread of the pool and
// hold neither an isolate nor an instance.
class ModuleCache {
 public:
  // The largest payload one module may cache: a bigger one is neither read
  // nor written.
  static constexpr size_t kPayloadLimit = 32u * 1024u * 1024u;

  // One `.bin` file: the source its payload was serialized from, and what V8
  // serialized.
  struct File {
    base::SHA1Digest source;
    std::vector<uint8_t> payload;
  };

  // One entry parsed from the bytes of a file: the source it belongs to, and
  // where its payload sits, with no copy of the payload.
  struct Layout {
    base::SHA1Digest source;
    size_t payload_at = 0;
    size_t payload_len = 0;
  };

  // The digest an entry is named by and checked against.
  static base::SHA1Digest DigestOf(base::span<const uint8_t> source);

  // One entry as it goes on disk, and back. Encode and Decode are the mirror
  // of the file for the tests: the write and the read of the cache go through
  // Put and Take. Encode writes the entry whole and refuses no length; the
  // limit is the one Parse and Put keep.
  static std::vector<uint8_t> Encode(const File& file,
                                     uint32_t tag,
                                     std::string_view build_key);
  static std::optional<File> Decode(base::span<const uint8_t> bytes,
                                    uint32_t tag,
                                    std::string_view build_key);

  // The layout of `bytes` where the magic, the format, the tag, the build key
  // and the payload length are the ones of this process and the payload fits
  // the file and the limit; nothing otherwise.
  static std::optional<Layout> Parse(base::span<const uint8_t> bytes,
                                     uint32_t tag,
                                     std::string_view build_key);

  // The file of `source` under `dir`: the name carries the source, the tag and
  // the SHA-1 of the build key, a fixed length whatever the name of the
  // client.
  static base::FilePath PathOf(const base::FilePath& dir,
                               const base::SHA1Digest& source,
                               uint32_t tag,
                               std::string_view build_key);

  // Writes `bytes` to `path` through a temporary file of its directory with
  // the `.tmp` suffix and a rename. Two writers of one path leave one whole
  // file, never a mixture; a failure removes the temporary, and one a crash
  // leaves is swept by Clean.
  static void WriteEntry(const base::FilePath& path,
                         std::vector<uint8_t> bytes);
  // One pass of the cleanup, on a thread of the pool: the entries no build
  // read for 30 days go, and the temporaries a died writer left for a day,
  // at most kCleanLimit of each.
  static void Clean(const base::FilePath& dir);

  // `dir` is `<cache dir of the user>/web0/host-modules`, and `build_key` the
  // name and the version of the client. The one pass of the cleanup of the
  // entries no build read for 30 days is posted here, on the first use of the
  // cache.
  ModuleCache(base::FilePath dir, std::string build_key);
  ModuleCache(const ModuleCache&) = delete;
  ModuleCache& operator=(const ModuleCache&) = delete;
  ~ModuleCache();

  // The cache of `source`, where the entry is whole and of this build. The
  // bytes belong to the result. Nothing where the file is absent, another
  // build's, torn, or refused by V8. On the thread of the isolate.
  std::unique_ptr<v8::ScriptCompiler::CachedData> Take(
      v8::Isolate* isolate,
      const base::SHA1Digest& source);

  // Writes the code cache of `script` for `source`, from a thread of the
  // pool. Nothing where V8 does not serialize the module, where the payload
  // is past the limit, or after Close. On the thread of the isolate.
  void Put(const base::SHA1Digest& source,
           v8::Local<v8::UnboundModuleScript> script);

  // V8 rejected the bytes Take answered: the entry is rewritten from the
  // module the compile made.
  void NoteRejected() { ++rejected_; }

  // The cache takes no write after this. A write already posted either
  // finishes, waited on by Drain, or is dropped at the shutdown of the pool.
  void Close() { closed_ = true; }

  // Waits, within a budget, for the writes posted so far: Stop calls it while
  // the pool is still up, so the entries of this run are on disk for the run
  // after. A write the wait misses is dropped at the shutdown of the pool.
  void Drain();

  // The four counters of the tests and of the benchmarks, as one line.
  std::string Summary() const;

 private:
  // The writes on the pool and the event that says none is left.
  struct WriteState;
  // The write of one entry, then one less write to wait for.
  static void WriteEntryAndCount(const base::FilePath& path,
                                 std::vector<uint8_t> bytes,
                                 std::shared_ptr<WriteState> state);

  base::FilePath PathOf(const base::SHA1Digest& source) const;

  base::FilePath dir_;
  std::string build_key_;
  uint32_t tag_;
  std::shared_ptr<WriteState> write_state_;
  bool closed_ = false;
  // The directory is made once, before the first write; a failure skips
  // every write of this runtime.
  bool dir_checked_ = false;
  bool dir_ready_ = false;
  int hit_ = 0;
  int miss_ = 0;
  int rejected_ = 0;
  int written_ = 0;
};

}  // namespace web0::host

#endif  // WEB0_CLIENT_HOST_MODULE_CACHE_H_
