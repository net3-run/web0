#include "web0/plugin/test_support.h"

#include <utility>

#include "base/no_destructor.h"
#include "base/strings/utf_string_conversions.h"
#include "web0/plugin/id.h"

namespace web0 {

int g_call_wakes = 0;
int g_sub_drops = 0;
int g_ui_runs = 0;
int g_ui_drops = 0;
int g_delivered = 0;
int32_t g_last_kind = -1;
int g_drop_kind = -1;
uint64_t g_last_request = 0;
bool g_close_prevent = false;
int g_close_callbacks = 0;
uint64_t g_close_request = 0;
int g_msg_delivered = 0;
int64_t g_msg_window = 0;
uint32_t g_msg_generation = 0;

namespace {

std::u16string& Title() {
  static base::NoDestructor<std::u16string> title;
  return *title;
}

HostRect& Bounds() {
  static HostRect bounds;
  return bounds;
}

std::string& Channel() {
  static base::NoDestructor<std::string> channel;
  return *channel;
}

std::vector<uint8_t>& Bytes() {
  static base::NoDestructor<std::vector<uint8_t>> bytes;
  return *bytes;
}

std::vector<size_t>& StoreSizes() {
  static base::NoDestructor<std::vector<size_t>> sizes;
  return *sizes;
}

std::vector<DeliveredRecord>& Records() {
  static base::NoDestructor<std::vector<DeliveredRecord>> records;
  return *records;
}

// The deliver of the page of the tests: it records the event, calls the
// callback of the subscription, and answers a close ask the test prevents.
void DeliverPageEvent(void* /* dispatch */,
                      const HostEventCallback& cb,
                      const HostEvent& event) {
  ++g_delivered;
  g_last_kind = event.kind;
  Title() = base::UTF8ToUTF16(event.title);
  Bounds() = event.state.bounds;
  g_last_request = event.request;
  Records().push_back({reinterpret_cast<uintptr_t>(cb.data), event.kind,
                       event.state.bounds.x});
  if (g_close_prevent && event.request != 0) {
    ++g_close_callbacks;
    g_close_request = event.request;
    HostService::Get().PreventClose(event.request);
  }
  if (cb.call) {
    const web0_pl_event_t raw = RawEventOf(event);
    cb.call(nullptr, cb.data, &raw);
  }
}

ContextRecord PageRecord(uint64_t token,
                         std::string_view origin,
                         scoped_refptr<base::SequencedTaskRunner> runner) {
  ContextRecord info;
  info.kind = CallerKind::kPage;
  info.origin = std::string(origin);
  info.token_hi = token >> 32;
  info.token_lo = token & 0xffffffffu;
  info.sink.runner = std::move(runner);
  info.sink.deliver = &DeliverPageEvent;
  // The page of a test takes the sends of the startup script the way a page
  // of the client does, by the token of its main frame (2002).
  info.msg_deliver = &DeliverHostMessageProbe;
  return info;
}

}  // namespace

void CountCallWake(uint64_t /* ctx */) {
  ++g_call_wakes;
}

void CountSubDrop(void* /* data */) {
  ++g_sub_drops;
}

void CountSubDropAfterEvent(void* /* data */) {
  g_drop_kind = g_last_kind;
  ++g_sub_drops;
}

void CountEvent(web0_pl_env_t /* env */,
                void* /* data */,
                const web0_pl_event_t* /* event */) {}

web0_pl_status_t RunUiTask(void* /* data */) {
  ++g_ui_runs;
  return WEB0_PL_OK;
}

void DropUiTask(void* /* data */) {
  ++g_ui_drops;
}

std::u16string& LastTitle() {
  return Title();
}

HostRect& LastBounds() {
  return Bounds();
}

std::string& MsgChannel() {
  return Channel();
}

std::vector<uint8_t>& MsgBytes() {
  return Bytes();
}

std::vector<size_t>& MsgStoreSizes() {
  return StoreSizes();
}

web0_pl_event_t RawEventOf(const HostEvent& event) {
  web0_pl_event_t raw = {};
  raw.kind = event.kind;
  raw.window_id = event.window_id;
  raw.generation = event.generation;
  raw.state.bounds = web0_pl_rect_t{event.state.bounds.x, event.state.bounds.y,
                                    event.state.bounds.width,
                                    event.state.bounds.height};
  raw.state.show = event.state.show;
  raw.state.on_top = event.state.on_top;
  raw.state.focused = event.state.focused;
  return raw;
}

void DeliverHostMessageProbe(void* /* dispatch */, const HostMessage& message) {
  ++g_msg_delivered;
  g_msg_window = message.window_id;
  g_msg_generation = message.generation;
  MsgChannel() = message.channel;
  MsgBytes() = message.bytes;
  StoreSizes().clear();
  for (const std::shared_ptr<v8::BackingStore>& store : message.store_li) {
    StoreSizes().push_back(store ? store->ByteLength() : 0);
  }
}

CallFixture::CallFixture() {
  call.abi_version = WEB0_PL_ABI_VERSION;
  call.struct_size = sizeof(call);
  call.waker.ctx = 42;
  call.waker.wake = &CountCallWake;
  g_call_wakes = 0;
}

web0_pl_ui_task_t UiTaskOf() {
  web0_pl_ui_task_t task = {};
  task.struct_size = sizeof(task);
  task.abi_version = WEB0_PL_ABI_VERSION;
  task.data = reinterpret_cast<void*>(7);
  task.run = &RunUiTask;
  task.drop = &DropUiTask;
  return task;
}

std::vector<DeliveredRecord>& DeliveredRecords() {
  return Records();
}

AppEventSink TestSink() {
  AppEventSink sink;
  sink.runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  sink.alive = std::make_shared<std::atomic<bool>>(true);
  return sink;
}

FakeHostUi::FakeHostUi()
    : runner_(base::MakeRefCounted<base::TestSimpleTaskRunner>()) {}

FakeHostUi::~FakeHostUi() = default;

bool FakeHostUi::OnUiThread() const {
  return false;
}

bool FakeHostUi::PostToUi(base::OnceClosure task) {
  if (refuse_post) {
    return false;
  }
  ++posted;
  runner_->PostTask(FROM_HERE, std::move(task));
  return true;
}

bool FakeHostUi::PostDelayedToUi(base::OnceClosure task,
                                 base::TimeDelta /* delay */) {
  if (refuse_post) {
    return false;
  }
  ++posted;
  delayed_li.push_back(std::move(task));
  return true;
}

void FakeHostUi::RunDelayedTasks() {
  std::vector<base::OnceClosure> run_li = std::move(delayed_li);
  delayed_li.clear();
  for (base::OnceClosure& task : run_li) {
    std::move(task).Run();
  }
}

void FakeHostUi::RunWindowOp(const WindowOp& op, Done done) {
  ++ops;
  last_op = op;
  HostResult result;
  result.window_id = op.window_id;
  result.generation = 3;
  result.cap = op.cap;
  result.state.bounds = HostRect{10, 20, 800, 600};
  result.state.show = WEB0_PL_SHOW_NORMAL;
  result.state.focused = 1;
  std::move(done).Run(result);
}

bool FakeHostUi::CheckWindow(const HostCaller& caller, int64_t window_id) {
  last_caller = caller;
  last_window = window_id;
  return check;
}

HostSender FakeHostUi::SenderOf(const HostCaller& caller) {
  last_sender_caller = caller;
  return HostSender{sender_id, sender_generation};
}

void FakeHostUi::SendMessage(int64_t window_id, HostMessage message) {
  ++sent;
  sent_window = window_id;
  sent_channel = message.channel;
  sent_bytes = message.bytes;
  sent_store_sizes.clear();
  for (const std::shared_ptr<v8::BackingStore>& store : message.store_li) {
    sent_store_sizes.push_back(store ? store->ByteLength() : 0);
  }
  sent_msg = std::move(message);
}

void FakeHostUi::KeepAliveChanged() {
  // The UI of a test reads the count the way the client does, on the same
  // thread, after the service let its lock go.
  keep_alive_any = HostService::Get().AnyKeepAlive();
  ++keep_alive_changes;
}

bool BlockingHostUi::PostToUi(base::OnceClosure task) {
  entered_.Signal();
  release_.Wait();
  return FakeHostUi::PostToUi(std::move(task));
}

HostServiceTest::HostServiceTest(HostUi* in_ui) : host_ui(in_ui ? in_ui : &ui) {
  g_call_wakes = 0;
  g_sub_drops = 0;
  g_ui_runs = 0;
  g_ui_drops = 0;
  g_delivered = 0;
  g_last_kind = -1;
  g_drop_kind = -1;
  g_last_request = 0;
  g_close_prevent = false;
  g_close_callbacks = 0;
  g_close_request = 0;
  g_msg_delivered = 0;
  g_msg_window = 0;
  g_msg_generation = 0;
  MsgChannel().clear();
  MsgBytes().clear();
  MsgStoreSizes().clear();
  HostService::Get().SetUi(host_ui);
  RegisterPage((uint64_t{1} << 32) | 2, "https://test", page_runner);
  HostService::Get().PublishCapabilities(0);
}

HostServiceTest::~HostServiceTest() {
  if (page != 0) {
    HostService::Get().UnregisterContext(page);
  }
  if (host != 0) {
    HostService::Get().UnregisterContext(host);
  }
  if (worker != 0) {
    HostService::Get().UnregisterContext(worker);
  }
  HostService::Get().SetUi(nullptr);
}

uint64_t HostServiceTest::RegisterPage(
    uint64_t in_token,
    std::string_view origin,
    scoped_refptr<base::SequencedTaskRunner> runner) {
  if (page != 0) {
    HostService::Get().UnregisterContext(page);
  }
  page = HostService::Get().RegisterContext(
      PageRecord(in_token, origin, std::move(runner)));
  DeliveredRecords().clear();
  g_sub_drops = 0;
  return page;
}

uint64_t HostServiceTest::RegisterHost() {
  return RegisterHost(host_runner);
}

uint64_t HostServiceTest::RegisterHost(
    scoped_refptr<base::SequencedTaskRunner> runner) {
  if (host != 0) {
    HostService::Get().UnregisterContext(host);
  }
  ContextRecord info;
  info.kind = CallerKind::kHost;
  info.sink.runner = std::move(runner);
  info.msg_deliver = &DeliverHostMessageProbe;
  host = HostService::Get().RegisterContext(std::move(info));
  return host;
}

uint64_t HostServiceTest::RegisterWorker(std::string_view origin) {
  if (worker != 0) {
    HostService::Get().UnregisterContext(worker);
  }
  ContextRecord info;
  info.kind = CallerKind::kWorker;
  info.origin = std::string(origin);
  info.sink.runner = worker_runner;
  worker = HostService::Get().RegisterContext(std::move(info));
  return worker;
}

HostResult HostServiceTest::Result(web0_pl_status_t* status) {
  HostResult result;
  *status = HostService::Get().TakeCall(page, token, &result);
  return result;
}

void HostServiceTest::Start(WindowOpKind kind, uint64_t* out_token) {
  WindowOp op;
  op.kind = kind;
  op.window_id = 5;
  CallFixture call;
  EXPECT_EQ(HostService::Get().StartOp(page, std::move(op), &call.call,
                                       out_token),
            WEB0_PL_OK);
}

uint64_t HostServiceTest::SubscribeAt(uint32_t mask, uint64_t at) {
  HostEventCallback cb;
  cb.data = reinterpret_cast<void*>(at);
  cb.call = &CountEvent;
  cb.drop = &CountSubDrop;
  uint64_t subscription = 0;
  EXPECT_EQ(HostService::Get().Subscribe(page, 5, mask, cb, &subscription),
            WEB0_PL_OK);
  return subscription;
}

}  // namespace web0
