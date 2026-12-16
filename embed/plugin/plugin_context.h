#ifndef WEB0_PLUGIN_PLUGIN_CONTEXT_H_
#define WEB0_PLUGIN_PLUGIN_CONTEXT_H_

#include <array>
#include <atomic>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "absl/container/flat_hash_map.h"
#include "absl/container/flat_hash_set.h"
#include "base/memory/scoped_refptr.h"
#include "base/task/sequenced_task_runner.h"
#include "url/origin.h"
#include "v8/include/v8-array-buffer.h"
#include "v8/include/v8-context.h"
#include "v8/include/v8-forward.h"
#include "v8/include/v8-function-callback.h"
#include "v8/include/v8-persistent-handle.h"
#include "v8/include/v8-primitive.h"
#include "v8/include/v8-promise.h"
#include "web0/include/web0_plugin.h"
#include "web0/plugin/async_task.h"
#include "web0/plugin/builtin.h"
#include "web0/plugin/callback.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/buffer.h"
#include "web0/plugin/handle.h"
#include "web0/plugin/plugin_env.h"
#include "web0/plugin/wake_table.h"

// The env a plugin gets on the thread of one JS context. 0303 adds the host
// calls to it; here it is the identity of the context.
struct web0_pl_env {
  void* context;
};

namespace web0 {

struct Plugin;
struct PluginFunction;
class PluginContext;

// The state of one event of a builtin subscription (1603): the host drops it on
// the thread of the context, once, and the function of the page goes there.
struct BuiltinEvent {
  PluginContext* self = nullptr;
  std::shared_ptr<std::atomic<bool>> alive;
  v8::Global<v8::Function> fn;
};

// One subscription of the message channel (1303): the channels the page
// watches, and the function it runs for each. The subscription lives in the
// context alone: the messages arrive on the thread of the context, through
// the deliverer of its record, and the host service has no part in them.
struct BuiltinMsg {
  PluginContext* self = nullptr;
  std::shared_ptr<std::atomic<bool>> alive;
  // The id of the subscription, from the space of the ids of the service, so
  // one `off` answers a subscription of the events and one of the messages
  // alike without a second table of ids.
  uint64_t id = 0;
  std::vector<std::string> channel_li;
  v8::Global<v8::Function> fn;
};

// The wake of the builtin calls of a context (1603): where a wake posts the
// drain, and the flag that says the context is still there. It is one entry of
// the process-wide wake table, by the id of the context.
struct ContextWake {
  PluginContext* context = nullptr;
  std::weak_ptr<std::atomic<bool>> alive;
  scoped_refptr<base::SequencedTaskRunner> runner;
  std::atomic<bool> posted{false};
};

using ContextWakeRef = std::shared_ptr<ContextWake>;

// The embedder data slot and tag of the plugin side of a JS context, away from
// the debugger's 0 and the runtime's 1 and 2 (1601). The tag tells a pointer of
// ours from another embedder's in the same slot, and from the slot of a wrapper
// object (3).
inline constexpr int kPluginContextSlot = 3;
inline constexpr v8::EmbedderDataTypeTag kPluginContextTag = 2;

// The plugin side of `context`, where one was installed.
inline PluginContext* ContextOf(v8::Local<v8::Context> context) {
  return static_cast<PluginContext*>(context->GetAlignedPointerFromEmbedderData(
      kPluginContextSlot, kPluginContextTag));
}

// The context of an env: the identity of the context the ABI hands out.
inline PluginContext* EnvContext(web0_pl_env_t env) {
  return env ? static_cast<PluginContext*>(env->context) : nullptr;
}

// The keys of the process: the id of `text`, interned once, and the string of
// a key in `self`, made once and kept by the id. A key names the same text in
// every context, so a fixed name is a table entry and no string of a call.
uint32_t InternKey(std::string_view text);
v8::MaybeLocal<v8::String> KeyOf(PluginContext* self, uint32_t id);

// The shared readers of the arguments of `web0:window`, for the page and for
// the startup script alike (1303). The handle of a window is an object of no
// readable id: the id and the generation live in private slots of it, where
// the functions of the module read them and JS cannot.
v8::Local<v8::Value> BuiltinWindowHandle(v8::Isolate* isolate,
                                         v8::Local<v8::Context> context,
                                         int64_t window_id,
                                         uint32_t generation);
// The window an argument names: the id of the private slot of a handle. 0
// where the value is no handle or names no window.
int64_t BuiltinWindowIdOf(v8::Local<v8::Context> context,
                          v8::Local<v8::Value> value);
// The capabilities of the platform, as a frozen object of the snapshot the
// UI side published.
v8::Local<v8::Value> BuiltinPlatformCap(v8::Isolate* isolate,
                                        v8::Local<v8::Context> context,
                                        uint32_t bits);
// The shape switches an object names: every key written is a bit of the
// shape, and a bit of `shape_have`, so a switch left out stays what it was.
bool BuiltinShapeOf(v8::Isolate* isolate,
                    v8::Local<v8::Context> context,
                    v8::Local<v8::Value> value,
                    uint32_t* shape,
                    uint32_t* shape_have);
// The rectangle of a window, as the `bounds` call answers with it.
v8::Local<v8::Object> BuiltinRectValue(v8::Isolate* isolate,
                                       v8::Local<v8::Context> context,
                                       const web0_pl_rect_t& rect);
// The answer of the `prevent` of a close callback: the ask of the close is
// prevented, and the window stays (1303). The data of the function is the id
// of the ask, as a word, so a function kept past its subscription names
// nothing live. The pages and the startup script share it (1303).
void BuiltinPreventClose(const v8::FunctionCallbackInfo<v8::Value>& info);
// The readers of the arguments of `web0:window`, shared by the page and the
// startup script (1303): the window id and the integer at `at`. A reader
// answers false where the argument is not there or not of the kind; a getter
// on the way may throw.
int64_t BuiltinWindowIdArg(v8::Local<v8::Context> context,
                           const v8::FunctionCallbackInfo<v8::Value>& info,
                           int at);
bool BuiltinIntArg(v8::Local<v8::Context> context,
                   const v8::FunctionCallbackInfo<v8::Value>& info,
                   int at,
                   int32_t* out);
// The kinds of events an `on` names: the mask of the ABI, or the names of
// the kinds in an array.
bool BuiltinEventMaskOf(v8::Isolate* isolate,
                        v8::Local<v8::Context> context,
                        v8::Local<v8::Value> value,
                        uint32_t* mask);
// The object of one event of a window, as the page and the startup script
// read it (1303): the kind, the window, the snapshot of the state, and, for
// a close ask, the function that prevents it as the second argument. Fills
// `arg_li` and answers how many arguments the callback takes.
int BuiltinEventArgs(v8::Isolate* isolate,
                     v8::Local<v8::Context> context,
                     const HostEvent& event,
                     v8::Local<v8::Value> (&arg_li)[2]);
// The bytes of one value of the host channel, as the structured clone of V8
// makes them, and the value those bytes carry back in the context that
// receives them (1303, 2002). The page and the startup script share both
// halves: false where the clone refuses the value, with the TypeError
// pending, and where the bytes are no message of the channel. `transfer_li`
// names the ArrayBuffers the wire never carries: the serializer writes their
// ids alone, and their backing stores go out with the bytes for the receiver
// to rebuild them over. The buffers stay whole here: the call site detaches
// them once the service took the message, stores included, and a call the
// cap or the service refuses leaves the sender nothing short of its bytes. A
// deserialization takes the stores in the order the ids went in.
bool SerializeMsgValue(v8::Isolate* isolate,
                       v8::Local<v8::Context> context,
                       v8::Local<v8::Value> value,
                       const std::vector<v8::Local<v8::ArrayBuffer>>& transfer_li,
                       std::vector<uint8_t>* out,
                       std::vector<std::shared_ptr<v8::BackingStore>>* out_store_li);
bool DeserializeMsgValue(v8::Isolate* isolate,
                         v8::Local<v8::Context> context,
                         const std::vector<uint8_t>& bytes,
                         const std::vector<std::shared_ptr<v8::BackingStore>>& store_li,
                         v8::Local<v8::Value>* out);
// The names of the channels an `onMsg` or an `onHostMsg` watches: a string,
// or an array of them. False where one is not a string, or the list is empty.
bool ChannelNamesOf(v8::Isolate* isolate,
                    v8::Local<v8::Context> context,
                    v8::Local<v8::Value> value,
                    std::vector<std::string>* out);

// Settles `resolver` with a value or an exception, and answers whether V8 took
// it. Settling runs no microtask: the checkpoint of a wake task comes after it,
// and a call settles the promise by hand. A refusal leaves an exception
// pending, which `rethrow` gives to the call under way, or this catch drops.
bool SettleResolver(v8::Isolate* isolate,
                    v8::Local<v8::Context> context,
                    v8::Local<v8::Promise::Resolver> resolver,
                    v8::Local<v8::Value> outcome,
                    bool resolved,
                    bool rethrow);

// The bytes the string slots of one call hold (0303) live in the arena of
// plugin_env.h: a text is written once into a page and read where it lies, and
// the end of a call only moves the cursor back.

// The web0 side of one JS context: `__web0Bind`, the plugin modules and the
// modules of the client it has bound, for a page, a worker or the startup
// script. It lives on the thread of the context, from DidCreateScriptContext
// to WillReleaseScriptContext (0302).
class PluginContext {
 public:
  // `runner` is the sequence of the context, where a pending future is polled
  // again; a context without one settles a pending future at once (0306).
  // `kind` is what the context is to the windows (1302), and `token_hi` and
  // `token_lo` are the words of the frame token, or of the worker token where
  // the host has one.
  PluginContext(v8::Isolate* isolate,
                v8::Local<v8::Context> context,
                const url::Origin& origin,
                scoped_refptr<base::SequencedTaskRunner> runner,
                CallerKind kind,
                uint64_t token_hi,
                uint64_t token_lo);
  PluginContext(const PluginContext&) = delete;
  PluginContext& operator=(const PluginContext&) = delete;
  ~PluginContext();

  // Installs `__web0Bind`, where the origin may import any loaded plugin.
  // False where the policy lets it import none: no global is added then.
  bool Install();

  // The object of `web0:<name>` for this context: the functions of the
  // plugin, or the exports of the module of the client, made on the first
  // bind and kept. The loaders fill the module they import from it (1603,
  // 1609).
  v8::MaybeLocal<v8::Object> Bind(std::string_view name);

  // The exports of `module` this context may see, cropped on the first ask
  // and kept: the bind, the synthetic module of the startup script and the
  // object of a page read one list (1603, 1703).
  const std::vector<const BuiltinExport*>& ExportsOf(
      const BuiltinModule& module);
  // The object of a builtin module, cropped by the grant of this context and
  // kept with the module. The functions of it are the entries of `BuiltinCall`
  // (1603, 1303).
  v8::MaybeLocal<v8::Object> BindBuiltin(const BuiltinModule& module);

  // Whether a module of a plugin was bound to this context: the table of the
  // plugins does not move from then on (1609).
  bool has_bound_module() const { return bound_module_; }

  // Lets the modules, the functions and the env go, and tells the plugin modules.
  void Release();

  // Lets the state of the context go: the plugin's own state, the closures, the
  // resources, the handles and the keys. `isolate` is the isolate of the
  // context, which is live whenever the call runs, the weak callback of a worker
  // included. It is a no-op once it ran.
  void Close(v8::Isolate* isolate);

  // Keeps the context alive by the global of the JS context: where the
  // worker goes, the weak callback deletes this and the bindings with it.
  // The frames own their context through the observer instead.
  void Watch();

  bool is_closed() const { return record_->closed; }
  // The id of this context in the host service, 0 before it registered.
  uint64_t host_id() const { return record_->id; }
  v8::Local<v8::Context> context() const { return context_.Get(isolate_); }
  v8::Isolate* isolate() const { return isolate_; }
  const url::Origin& origin() const { return origin_; }
  // The sequence of the context, where the channel calls of the plugin run; a
  // context without one answers WEB0_PL_ERR_STATE to a channel call.
  const scoped_refptr<base::SequencedTaskRunner>& runner() const {
    return record_->sink.runner;
  }

  // The env of this context, as the plugin sees it, and the group of host
  // calls over it (0303) in plugin_env.cc.
  web0_pl_env_t env() { return &env_; }
  // The handles of the values the plugin owns and keeps (0304).
  PluginHandle& handle() { return handle_; }
  // The allocations, the pins and the borrows of the bytes (0305).
  BufferTable& buffer() { return buffer_; }
  // The futures of the plugin that are pending (0306).
  AsyncTable& async() { return async_; }
  // The channels of the callbacks of the page (0308).
  ChannelTable& channel() { return channel_; }
  // The interned keys of this context: an id of the process-wide table, made
  // into a V8 string once. The globals go with `Release`, so the handles of a
  // context do not outlive it.
  std::vector<v8::Global<v8::String>>& key_li() { return key_li_; }
  // The bytes of the string slots of the call under way.
  TextArena& text() { return text_; }
  std::vector<std::shared_ptr<v8::BackingStore>>& buf_li() { return buf_li_; }

  // One call of a method of a resource, on the thread of its context: the
  // wrapper object is arg 0, and the descriptor of the method rides on the
  // function as its data (0308).
  static void MethodCallback(const v8::FunctionCallbackInfo<v8::Value>& info);

  // Runs one call of a channel on the thread of the context and swallows what
  // it throws; the task drops its descriptor either way (0308).
  void RunChannel(ChannelEntry& entry, ChannelTask& task);

 private:
  // One call of a builtin function: the promise the page waits for, and what
  // the result of the call resolves it with (1603, 1303). `kHandle` answers
  // the opaque handle of a window, `kBounds` its rectangle, `kTitle` its
  // text, and `kVoid` nothing.
  enum class BuiltinResult { kHandle, kBounds, kTitle, kVoid };
  struct BuiltinCallEntry {
    v8::Global<v8::Promise::Resolver> resolver;
    BuiltinResult result = BuiltinResult::kVoid;
  };

  bool AnyAllowed() const;
  // Whether a module of the client is available to this context at all: one
  // of the caller kind of the platform, whether the grant crops it or not.
  bool AnyBuiltin() const;
  // The capability set of the window this context speaks for, from the
  // snapshot of the UI thread. 0 where the snapshot has no entry: fail closed.
  uint32_t BuiltinGrant() const;
  // Starts one call of a builtin function on the UI thread, with the promise
  // of the page.
  void StartBuiltinCall(WindowOp op,
                        BuiltinResult result,
                        const v8::FunctionCallbackInfo<v8::Value>& info);
  // Settles the promise of one call, or rejects it with an Error that names
  // the reason.
  void SettleBuiltinCall(BuiltinCallEntry& call,
                         web0_pl_status_t status,
                         const HostResult& result);
  // Takes every builtin call the UI thread completed, on the thread of the
  // context. A wake posts it once; a call still pending waits for the next.
  void DrainBuiltinCalls();
  // Lets one event of a builtin subscription go, on the thread of the context.
  void ForgetBuiltinEvent(BuiltinEvent* event);
  // Lets one subscription of the message channel go, on the thread of the
  // context (1303). The subscriptions of `onMsg` live here, outside the host
  // service: the messages of a page arrive on the page's own thread.
  void ForgetBuiltinMsg(BuiltinMsg* sub);
  // Runs the callbacks of the message channel with `data`, on the thread of
  // the context. A page hears the channel and the value; the startup script
  // hears the handle of the window that sent and the value. What a callback
  // throws is caught and logged (1303).
  void DeliverBuiltinMsg(v8::Isolate* isolate,
                         v8::Local<v8::Context> context,
                         const HostMessage& message,
                         v8::Local<v8::Value> data);
  // One message of the host channel on its way to the startup script: the
  // deliverer of `ContextRecord::msg_deliver`, with the bytes read back on the
  // thread of the context (1303).
  static void BuiltinMsgDeliver(void* dispatch, const HostMessage& message);
  // The waker of a builtin call: an id of the process, and one drain on the
  // sequence of the context.
  static void WakeBuiltin(uint64_t id);
  static void DrainBuiltinTask(ContextWakeRef wake);
  static void BuiltinCall(const v8::FunctionCallbackInfo<v8::Value>& info);
  // One event of a builtin subscription: the callback of the page, entered on
  // the thread of its context.
  static void BuiltinEventCall(web0_pl_env_t env,
                               void* data,
                               const web0_pl_event_t* event);
  static void DropBuiltinEvent(void* data);
  // The hidden receiver of the messages of the host channel (1303, 2002):
  // the global `__web0Msg`, which the client installs but never calls — the
  // client delivers a message through the record of the context instead. A
  // page may call it with the channel and a value of its own, which reaches
  // the callbacks of its own subscriptions and nothing else.
  static void MsgCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
  bool Prepare(const Plugin& plugin, std::string_view name);
  void Throw(std::string_view text);
  // Refuses the arguments of a call with a TypeError. The code of an argument
  // may have thrown on its way here: that exception stays the one the page
  // sees, and nothing is thrown over it.
  void Refuse(std::string_view text);
  // Throws an Error that wears `name`: a refused builtin import names the
  // reason, as a refused promise does (1603).
  void ThrowNamed(std::string_view name, std::string_view text);
  // Lets the string of every key of this context go, on the thread of its
  // isolate.
  void ResetKeys();

  static void BindCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
  static void CallCallback(const v8::FunctionCallbackInfo<v8::Value>& info);
  // The call of one entry, of a function or of a method: `method` reads the
  // receiver of the call, `info.This()`, as arg 0.
  void RunEntry(const v8::FunctionCallbackInfo<v8::Value>& info,
                const PluginFunction& fn,
                bool method);
  static void OnWeak(const v8::WeakCallbackInfo<PluginContext>& info);
  static void OnWeakCollected(const v8::WeakCallbackInfo<PluginContext>& info);
  // One event of a window subscription, on the thread of the context: it
  // enters the context, calls the callback of the plugin, and swallows what
  // the callback throws (1302).
  static void DeliverEvent(void* dispatch,
                           const HostEventCallback& cb,
                           const HostEvent& event);

  // The promise of the future the entry answered with (0306): the table keeps
  // it, the first poll settles it or leaves it pending, and the waker polls it
  // again on the runner.
  v8::MaybeLocal<v8::Value> CallFuture(web0_pl_future_t* future);
  // The result of one poll: the future is pending still, it settled and the
  // promise with it, or V8 refused the settle.
  enum class PollResult { kPending, kSettled, kSettleFailed };
  // One poll of the future `id` on the thread of the context, and the settle of
  // its promise where the poll is done. `rethrow` makes a refusal of V8 an
  // exception of the call under way, where the poll runs in one.
  PollResult PollOnce(uint64_t id, web0_pl_future_t& future, bool rethrow);
  // The poll of a pending future, on the runner: the promise settles and the
  // microtasks of the settle run here, where a reentry may close the context.
  void PollFuture(FutureEntry& entry);
  // Settles the promise of `id` with the result of a poll, then drops the
  // future and forgets both. False where V8 refused the settle: the exception
  // of the refusal is caught and logged, and the promise stays pending.
  [[nodiscard]] bool SettleFuture(uint64_t id,
                                  web0_pl_status_t status,
                                  const web0_pl_slot_t& ret,
                                  v8::Local<v8::Value> thrown,
                                  bool rethrow);
  // Rejects the promise of `id` with an `Error` the host makes, then drops the
  // future and forgets both. False where V8 refused the settle.
  [[nodiscard]] bool RejectFuture(uint64_t id, std::string_view text, bool rethrow);

  v8::Isolate* isolate_;
  v8::Global<v8::Context> context_;
  url::Origin origin_;
  // What the plugin side knows of the context is the record the host service
  // holds (1706): its identity, the sequence where its events run, the flag of
  // its life, and the budget of what it hands to another thread. The record
  // outlives the registration, so a task that reads a field after the close
  // reads a value, never a freed context.
  std::shared_ptr<ContextRecord> record_;
  // The grant of a worker, resolved once when the context is made: the
  // windows of its origin may change while it runs, and a capability it did
  // not have at birth is never gained from a window that went away (1603).
  uint32_t builtin_grant_ = 0;
  web0_pl_env env_;
  absl::flat_hash_map<std::string, v8::Global<v8::Object>> module_li_;
  std::vector<const Plugin*> created_li_;
  // A plugin is prepared once per context, on its first import; one that
  // failed to prepare is refused from then on.
  absl::flat_hash_set<std::string> prepared_li_;
  absl::flat_hash_set<std::string> failed_li_;
  // The keys of this context, by the id of the process-wide table: an id is
  // dense from 1, so the vector indexes it.
  std::vector<v8::Global<v8::String>> key_li_;
  // The bytes of the string slots of the calls under way: the host reads them
  // after an entry returns. A call marks the arena when it starts and moves the
  // cursor back when it ends, so a call nested by a getter or a proxy trap only
  // releases what it added, and the bytes of the call around it stay.
  TextArena text_;
  std::vector<std::shared_ptr<v8::BackingStore>> buf_li_;
  // The resources, the closures and the handles of the plugin (0304).
  PluginHandle handle_;
  // The allocations, the pins and the borrows of the bytes (0305).
  BufferTable buffer_;
  // The futures that are pending (0306), and the promises they will settle,
  // kept strong so a promise the page dropped waits for its task.
  AsyncTable async_;
  absl::flat_hash_map<uint64_t, v8::Global<v8::Promise::Resolver>> resolver_li_;
  // The channels of the callbacks of the page (0308).
  ChannelTable channel_;
  // The builtin calls that wait for the UI thread, by the token of the call
  // (1603), and the events of the subscriptions of the page.
  absl::flat_hash_map<uint64_t, BuiltinCallEntry> builtin_call_li_;
  absl::flat_hash_set<BuiltinEvent*> builtin_event_li_;
  // The subscriptions of the message channel (1303), by the pointer of the
  // entry: few, and walked by channel on arrival.
  absl::flat_hash_set<BuiltinMsg*> msg_sub_li_;
  // The exports of the modules of the client this context may see, cropped on
  // the first ask (1703), by the id of the module.
  using ExportLi = std::optional<std::vector<const BuiltinExport*>>;
  std::array<ExportLi, kBuiltinModuleCount> export_li_;
  // A module of a plugin was bound here (1609).
  bool bound_module_ = false;
  // A worker context is kept by the global of its JS context; the callback
  // below lets it go with that context.
  v8::Global<v8::Object> weak_anchor_;
};

// The bytes one call added to the arena of the slots and to the exclusive
// borrows of the buffers, cut back when the call ends. A call nested inside
// another one takes its own marks after these, so its end leaves the bytes and
// the borrows of the call around it in place, a call that threw too.
class RetainFrame {
 public:
  explicit RetainFrame(PluginContext& context)
      : RetainFrame(context.text(), context.buf_li(), context.handle(),
                    context.buffer()) {}
  // The frame of a call over the state of a context, for the places that hold
  // no context of their own, a test among them.
  RetainFrame(TextArena& text,
              std::vector<std::shared_ptr<v8::BackingStore>>& buf_li,
              PluginHandle& handle,
              BufferTable& buffer)
      : text_(text),
        buf_li_(buf_li),
        handle_(handle),
        buffer_(buffer),
        text_mark_(text.mark()),
        buf_mark_(buf_li.size()),
        borrow_mark_(handle.EnterCall()),
        store_mark_(buffer.EnterCall()) {}

  RetainFrame(const RetainFrame&) = delete;
  RetainFrame& operator=(const RetainFrame&) = delete;

  ~RetainFrame() {
    buffer_.LeaveCall(store_mark_);
    handle_.LeaveCall(borrow_mark_);
    text_.Reset(text_mark_);
    if (buf_li_.size() > buf_mark_) {
      buf_li_.resize(buf_mark_);
    }
  }

 private:
  TextArena& text_;
  std::vector<std::shared_ptr<v8::BackingStore>>& buf_li_;
  PluginHandle& handle_;
  BufferTable& buffer_;
  TextArena::Mark text_mark_;
  size_t buf_mark_;
  size_t borrow_mark_;
  size_t store_mark_;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_PLUGIN_CONTEXT_H_
