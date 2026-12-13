// The support the tests of the plugin layer share (1709): the UI thread of a
// test, the contexts a test registers, and the conversion of a host event to
// the struct of the ABI. One home, so a case writes no fixture of its own.

#ifndef WEB0_PLUGIN_TEST_SUPPORT_H_
#define WEB0_PLUGIN_TEST_SUPPORT_H_

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "base/memory/scoped_refptr.h"
#include "base/synchronization/waitable_event.h"
#include "base/task/sequenced_task_runner.h"
#include "base/test/test_simple_task_runner.h"
#include "base/time/time.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "v8/include/v8-array-buffer.h"
#include "web0/include/web0_plugin.h"
#include "web0/client/lifecycle.h"
#include "web0/plugin/delivery.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/window_op.h"

namespace web0 {

// The probes of the tests: the wakes, the drops, the UI tasks and the events
// the host delivered.
extern int g_call_wakes;
extern int g_sub_drops;
extern int g_ui_runs;
extern int g_ui_drops;
extern int g_delivered;
extern int32_t g_last_kind;
extern int g_drop_kind;
extern uint64_t g_last_request;
extern bool g_close_prevent;
extern int g_close_callbacks;
extern uint64_t g_close_request;
extern int g_msg_delivered;
extern int64_t g_msg_window;
extern uint32_t g_msg_generation;

void CountCallWake(uint64_t ctx);
void CountSubDrop(void* data);
void CountSubDropAfterEvent(void* data);
void CountEvent(web0_pl_env_t env, void* data, const web0_pl_event_t* event);
web0_pl_status_t RunUiTask(void* data);
void DropUiTask(void* data);

std::u16string& LastTitle();
HostRect& LastBounds();
std::string& MsgChannel();
std::vector<uint8_t>& MsgBytes();
std::vector<size_t>& MsgStoreSizes();

// One event of the host as the ABI carries it.
web0_pl_event_t RawEventOf(const HostEvent& event);

// The message of the startup script, as the deliver of a test reads it.
void DeliverHostMessageProbe(void* dispatch, const HostMessage& message);

// One call of a test, with the waker of a plugin and the struct of this ABI.
struct CallFixture {
  web0_pl_call_t call = {};
  CallFixture();
};

// One UI task of a test, with the run and drop it counts.
web0_pl_ui_task_t UiTaskOf();

// The app event sink of a test: the runner only holds the deliveries the test
// does not make.
AppEventSink TestSink();

// One event the deliver of the page recorded: the data of its subscription,
// the kind, and the x of the bounds it carried.
struct DeliveredRecord {
  uint64_t subscription = 0;
  int32_t kind = -1;
  int32_t x = 0;
};

std::vector<DeliveredRecord>& DeliveredRecords();

// The UI thread of a test: the tasks the service posts run when the test says
// so, and the window operations answer what the test wrote.
class FakeHostUi : public HostUi {
 public:
  FakeHostUi();
  ~FakeHostUi() override;

  bool OnUiThread() const override;

  bool PostToUi(base::OnceClosure task) override;
  bool PostDelayedToUi(base::OnceClosure task, base::TimeDelta delay) override;
  void RunWindowOp(const WindowOp& op, Done done) override;
  bool CheckWindow(const HostCaller& caller, int64_t window_id) override;
  HostSender SenderOf(const HostCaller& caller) override;
  void SendMessage(int64_t window_id, HostMessage message) override;
  void KeepAliveChanged() override;

  // Runs the tasks whose delay the test holds, in the order they came.
  void RunDelayedTasks();
  // The tasks the UI thread holds, without their delays.
  size_t NumPendingTasks() const { return runner_->NumPendingTasks(); }
  void RunPendingTasks() { runner_->RunPendingTasks(); }

  scoped_refptr<base::TestSimpleTaskRunner> runner_;
  // The tasks with a delay, which RunPendingTasks does not take.
  std::vector<base::OnceClosure> delayed_li;
  bool refuse_post = false;
  bool check = true;
  int posted = 0;
  int ops = 0;
  int64_t last_window = 0;
  HostCaller last_caller;
  WindowOp last_op;
  // The message channel (1303, 2002): who the resolve answers for a sender,
  // and what the SendMessage of the startup script carried.
  int64_t sender_id = 5;
  uint32_t sender_generation = 7;
  HostCaller last_sender_caller;
  int sent = 0;
  int64_t sent_window = 0;
  std::string sent_channel;
  std::vector<uint8_t> sent_bytes;
  std::vector<size_t> sent_store_sizes;
  // The message itself, stores included, for a test that hands it on the way
  // HostServiceUi does (2002).
  HostMessage sent_msg;
  // The keep-alive edges the service announced (2003): what the app heard,
  // and how often it heard it.
  bool keep_alive_any = false;
  int keep_alive_changes = 0;
};

// The UI thread of a test that holds the post of the service until the test
// lets it go.
class BlockingHostUi : public FakeHostUi {
 public:
  bool PostToUi(base::OnceClosure task) override;

  base::WaitableEvent entered_{base::WaitableEvent::ResetPolicy::AUTOMATIC,
                               base::WaitableEvent::InitialState::NOT_SIGNALED};
  base::WaitableEvent release_{base::WaitableEvent::ResetPolicy::AUTOMATIC,
                               base::WaitableEvent::InitialState::NOT_SIGNALED};
};

// The service of a test: a page registered with the deliver of the tests, a
// host and a worker the case registers where it needs them.
class HostServiceTest : public testing::Test {
 public:
  // `ui` is the UI side of the test; null makes one of the fixture.
  explicit HostServiceTest(HostUi* ui = nullptr);
  ~HostServiceTest() override;

  // The fixture is used as a plain member of a TEST(), never as a TEST_F.
  void TestBody() override {}

  // Registers a context, replacing the one the fixture registered. `token` is
  // the (hi, lo) of the frame token in one word.
  uint64_t RegisterPage(uint64_t token,
                        std::string_view origin,
                        scoped_refptr<base::SequencedTaskRunner> runner);
  uint64_t RegisterHost();
  uint64_t RegisterHost(scoped_refptr<base::SequencedTaskRunner> runner);
  uint64_t RegisterWorker(std::string_view origin);

  HostResult Result(web0_pl_status_t* status = nullptr);
  void Start(WindowOpKind kind, uint64_t* out_token);
  // One subscription of the page whose data is `at`.
  uint64_t SubscribeAt(uint32_t mask, uint64_t at);

  FakeHostUi ui;
  HostUi* host_ui;
  scoped_refptr<base::TestSimpleTaskRunner> page_runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  scoped_refptr<base::TestSimpleTaskRunner> host_runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  scoped_refptr<base::TestSimpleTaskRunner> worker_runner =
      base::MakeRefCounted<base::TestSimpleTaskRunner>();
  uint64_t page = 0;
  uint64_t host = 0;
  uint64_t worker = 0;
  uint64_t token = 0;
};

}  // namespace web0

#endif  // WEB0_PLUGIN_TEST_SUPPORT_H_
