#include "web0/client/test/v8_env.h"

#include <memory>

#include "base/check.h"
#include "base/files/file_path.h"
#include "base/path_service.h"
#include "gin/array_buffer.h"
#include "gin/public/isolate_holder.h"
#include "gin/v8_initializer.h"
#include "v8/include/libplatform/libplatform.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-initialization.h"
#include "v8/include/v8-isolate.h"

namespace web0 {

namespace {

void SetFlags(const V8Env::Options& options) {
  if (!options.freeze_flags) {
    v8::V8::SetFlagsFromString("--no-freeze-flags-after-init");
  }
  if (options.expose_gc) {
    v8::V8::SetFlagsFromString("--expose-gc");
  }
}

void LoadSnapshot() {
  base::FilePath snapshot;
  CHECK(base::PathService::Get(base::DIR_EXE, &snapshot));
  snapshot = snapshot.Append(FILE_PATH_LITERAL("snapshot_blob.bin"));
  v8::V8::InitializeExternalStartupDataFromFile(snapshot.value().c_str());
}

}  // namespace

V8Env::V8Env(Options options) : options_(options) {
  SetFlags(options_);
  if (options_.gin) {
#if defined(V8_USE_EXTERNAL_STARTUP_DATA)
    gin::V8Initializer::LoadV8Snapshot();
#endif
    gin::IsolateHolder::Initialize(gin::IsolateHolder::kNonStrictMode,
                                   gin::ArrayBufferAllocator::SharedInstance());
    return;
  }
  platform_ = v8::platform::NewDefaultPlatform().release();
  v8::V8::InitializePlatform(platform_);
  LoadSnapshot();
  CHECK(v8::V8::Initialize());
  if (!options_.create_isolate) {
    return;
  }
  v8::Isolate::CreateParams params;
  allocator_ = v8::ArrayBuffer::Allocator::NewDefaultAllocator();
  params.array_buffer_allocator = allocator_;
  cpp_heap_ = v8::CppHeap::Create(platform_, v8::CppHeapCreateParams({})).release();
  params.cpp_heap = cpp_heap_;
  isolate_ = v8::Isolate::New(params);
  // The isolate owns the heap now.
  cpp_heap_ = nullptr;
}

V8Env::~V8Env() {
  if (isolate_) {
    isolate_->Dispose();
    isolate_ = nullptr;
  }
  delete allocator_;
  allocator_ = nullptr;
  if (options_.gin) {
    v8::V8::Dispose();
    return;
  }
  v8::V8::Dispose();
  v8::V8::DisposePlatform();
  delete platform_;
  platform_ = nullptr;
}

}  // namespace web0
