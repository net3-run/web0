// The V8 of a test binary (1709): the flags, the platform, the startup data,
// and, where the test runs its own isolate, the isolate itself. One place, so
// the tests of the plugin context and of the client's runtime start V8 the
// same way and tear it down the same way.

#ifndef WEB0_CLIENT_TEST_V8_ENV_H_
#define WEB0_CLIENT_TEST_V8_ENV_H_

#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-cppgc.h"
#include "v8/include/v8-forward.h"

namespace web0 {

class V8Env {
 public:
  struct Options {
    // Forces collections, which the finalizer tests ask for.
    bool expose_gc = false;
    // Leaves the flags open after the first initialization, as the runtime
    // test sets a flag of its own later.
    bool freeze_flags = true;
    // Starts V8 on the platform of gin, whose isolate holder the runtime
    // makes; the raw platform stands alone otherwise.
    bool gin = false;
    // Makes the isolate the test runs its contexts on.
    bool create_isolate = false;
  };

  explicit V8Env(Options options);
  V8Env(const V8Env&) = delete;
  V8Env& operator=(const V8Env&) = delete;
  ~V8Env();

  v8::Isolate* isolate() const { return isolate_; }
  v8::Platform* platform() const { return platform_; }

 private:
  Options options_;
  v8::Platform* platform_ = nullptr;
  v8::Isolate* isolate_ = nullptr;
  v8::ArrayBuffer::Allocator* allocator_ = nullptr;
  v8::CppHeap* cpp_heap_ = nullptr;
};

}  // namespace web0

#endif  // WEB0_CLIENT_TEST_V8_ENV_H_
