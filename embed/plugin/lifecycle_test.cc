// The lifecycle of the application, without a browser (1604): the
// keep-alive sources, and the ask the startup script may answer. The hub of
// the app events answers what a subscription says and what an ask decided;
// its deliveries need the thread of the script, and stay with the end-to-end
// cases of the card.
#include <utility>
#include <vector>

#include "base/test/test_simple_task_runner.h"
#include "testing/gtest/include/gtest/gtest.h"
#include "web0/client/lifecycle.h"
#include "web0/plugin/host_service.h"
#include "web0/plugin/id.h"

namespace web0 {
namespace {

// A sink for the tests: the runner only holds the deliveries that the tests
// do not make; the asks and the subscriptions answer without a delivery.
AppEventSink TestSink() {
  AppEventSink sink;
  sink.runner = base::MakeRefCounted<base::TestSimpleTaskRunner>();
  sink.alive = std::make_shared<std::atomic<bool>>(true);
  return sink;
}

TEST(Id, TheKindOfAWordNamesItsTable) {
  const IdKind kind_li[] = {IdKind::kCall,   IdKind::kSubscription,
                            IdKind::kMessage, IdKind::kWaker,
                            IdKind::kChannel, IdKind::kAppEvent,
                            IdKind::kAsk};
  uint64_t last = 0;
  for (IdKind kind : kind_li) {
    const uint64_t id = AllocId(kind);
    // One counter: a word never names two entries, and a script gets the
    // counter back as it held it (1707).
    EXPECT_NE(id, 0u);
    EXPECT_NE(id, last);
    EXPECT_EQ(IdKindOf(id), kind);
    EXPECT_EQ(IdOf(kind, IdNumber(id)), id);
    last = id;
  }
}

TEST(Lifecycle, KeepAliveCountsEachSourceOnce) {
  KeepAlive keep_alive;
  EXPECT_FALSE(keep_alive.Any());
  keep_alive.Add(KeepAliveSource::kScript);
  EXPECT_TRUE(keep_alive.Any());
  // Adding what is there again is nothing: one source of the script,
  // however often it calls (1604).
  keep_alive.Add(KeepAliveSource::kScript);
  keep_alive.Add(KeepAliveSource::kScript);
  EXPECT_TRUE(keep_alive.Any());
  // The other source keeps the app alive while the script is gone.
  keep_alive.Add(KeepAliveSource::kTray);
  keep_alive.Release(KeepAliveSource::kScript);
  EXPECT_TRUE(keep_alive.Any());
  keep_alive.Release(KeepAliveSource::kScript);
  EXPECT_TRUE(keep_alive.Any());
  keep_alive.Release(KeepAliveSource::kTray);
  EXPECT_FALSE(keep_alive.Any());
}

TEST(Lifecycle, KeepAliveProcessTableKeepsSources) {
  KeepAlive& keep_alive = ProcessKeepAlive();
  keep_alive.Release(KeepAliveSource::kScript);
  keep_alive.Release(KeepAliveSource::kTray);
  EXPECT_FALSE(keep_alive.Any());
  keep_alive.Add(KeepAliveSource::kScript);
  EXPECT_TRUE(keep_alive.Any());
  keep_alive.Release(KeepAliveSource::kScript);
  EXPECT_FALSE(keep_alive.Any());
}

TEST(Lifecycle, AskAnswerWins) {
  PendingAsk ask;
  EXPECT_EQ(ask.state(), PendingAsk::State::kPending);
  EXPECT_TRUE(ask.Answer(true));
  EXPECT_EQ(ask.state(), PendingAsk::State::kOpen);
  // A second answer, and one after the verdict, change nothing.
  EXPECT_FALSE(ask.Answer(true));
  EXPECT_FALSE(ask.Answer(false));
  EXPECT_FALSE(ask.Timeout());
  EXPECT_EQ(ask.state(), PendingAsk::State::kOpen);
}

TEST(Lifecycle, AskPreventWins) {
  PendingAsk ask;
  EXPECT_TRUE(ask.Answer(false));
  EXPECT_EQ(ask.state(), PendingAsk::State::kBlocked);
  // A repeated prevent is nothing, and the deadline cannot take a decided
  // ask (1604).
  EXPECT_FALSE(ask.Answer(false));
  EXPECT_FALSE(ask.Answer(true));
  EXPECT_FALSE(ask.Timeout());
  EXPECT_EQ(ask.state(), PendingAsk::State::kBlocked);
}

TEST(Lifecycle, AskTimeoutWinsAndLateAnswerIsIgnored) {
  PendingAsk ask;
  EXPECT_TRUE(ask.Timeout());
  EXPECT_EQ(ask.state(), PendingAsk::State::kTimedOut);
  // The script answered after the deadline: the verdict stays the one the
  // deadline made (1604).
  EXPECT_FALSE(ask.Answer(true));
  EXPECT_FALSE(ask.Answer(false));
  EXPECT_EQ(ask.state(), PendingAsk::State::kTimedOut);
}

TEST(Lifecycle, EventNamesAreAClosedVocabulary) {
  const std::vector<std::pair<std::string_view, AppEventKind>> name_li = {
      {"before_quit", AppEventKind::kBeforeQuit},
      {"window_all_closed", AppEventKind::kWindowAllClosed},
      {"new_window", AppEventKind::kNewWindow},
      {"unresponsive", AppEventKind::kUnresponsive},
      {"error", AppEventKind::kError},
  };
  for (const auto& [name, kind] : name_li) {
    ASSERT_TRUE(AppEventOfName(name).has_value()) << name;
    EXPECT_EQ(*AppEventOfName(name), kind) << name;
    EXPECT_EQ(AppEventName(kind), name);
  }
  EXPECT_FALSE(AppEventOfName("before-quit").has_value());
  EXPECT_FALSE(AppEventOfName("").has_value());
  EXPECT_FALSE(AppEventOfName("quit").has_value());
}

TEST(Lifecycle, HubSubscriptionsComeAndGo) {
  AppEvents& events = AppEvents::Get();
  events.Reset();
  EXPECT_FALSE(events.HasSubscriber(AppEventKind::kBeforeQuit));
  int drops = 0;
  AppEventCallback callback;
  callback.data = &drops;
  callback.call = [](void* /* data */, const AppEventPayload&) {};
  callback.drop = [](void* data) { ++*static_cast<int*>(data); };
  // No sink, no subscription: the runtime is not up (1604).
  EXPECT_EQ(events.Subscribe(AppEventBit(AppEventKind::kBeforeQuit), callback),
            0u);
  events.SetSink(TestSink());
  const uint64_t subscription = events.Subscribe(
      AppEventBit(AppEventKind::kBeforeQuit) |
          AppEventBit(AppEventKind::kWindowAllClosed),
      callback);
  EXPECT_NE(subscription, 0u);
  EXPECT_TRUE(events.HasSubscriber(AppEventKind::kBeforeQuit));
  EXPECT_TRUE(events.HasSubscriber(AppEventKind::kWindowAllClosed));
  EXPECT_FALSE(events.HasSubscriber(AppEventKind::kError));
  // A mask outside the vocabulary is no subscription.
  EXPECT_EQ(events.Subscribe(~kAppEventAll, callback), 0u);
  EXPECT_EQ(events.Subscribe(0, callback), 0u);
  events.Unsubscribe(subscription);
  EXPECT_EQ(drops, 1);
  EXPECT_FALSE(events.HasSubscriber(AppEventKind::kBeforeQuit));
  // A second end of the same subscription is nothing.
  events.Unsubscribe(subscription);
  EXPECT_EQ(drops, 1);
  events.Reset();
}

TEST(Lifecycle, HubAsksDecideOnce) {
  AppEvents& events = AppEvents::Get();
  events.Reset();
  events.SetSink(TestSink());
  const uint64_t ask = events.OpenAsk();
  EXPECT_EQ(events.AskState(ask), PendingAsk::State::kPending);
  // The script holds the exit (1604).
  EXPECT_TRUE(events.AnswerAsk(ask, false));
  EXPECT_EQ(events.AskState(ask), PendingAsk::State::kBlocked);
  // Whatever came later is nothing, the deadline included.
  EXPECT_FALSE(events.AnswerAsk(ask, true));
  EXPECT_FALSE(events.TimeoutAsk(ask));
  EXPECT_EQ(events.AskState(ask), PendingAsk::State::kBlocked);
  events.CloseAsk(ask);
  EXPECT_FALSE(events.AskState(ask).has_value());
  // An ask that is gone takes no answer: the word of a callback that stayed
  // past its event names nothing live (1604).
  EXPECT_FALSE(events.AnswerAsk(ask, true));
  EXPECT_FALSE(events.TimeoutAsk(ask));
  events.Reset();
}

TEST(Lifecycle, HubIdsNeverRepeat) {
  AppEvents& events = AppEvents::Get();
  events.Reset();
  events.SetSink(TestSink());
  AppEventCallback callback;
  callback.data = &events;
  callback.call = [](void* /* data */, const AppEventPayload&) {};
  callback.drop = [](void*) {};
  const uint64_t subscription = events.Subscribe(kAppEventAll, callback);
  const uint64_t ask = events.OpenAsk();
  const uint64_t another = events.OpenAsk();
  // One counter for the subscriptions and the asks: a word a script holds
  // names one thing of the process for as long as the process lives (1604).
  EXPECT_NE(subscription, ask);
  EXPECT_NE(subscription, another);
  EXPECT_NE(ask, another);
  const uint64_t decided = events.OpenAsk();
  EXPECT_TRUE(events.AnswerAsk(decided, true));
  events.CloseAsk(decided);
  const uint64_t reused = events.OpenAsk();
  // A closed ask may give its place away, but no word alive names two asks.
  EXPECT_NE(reused, subscription);
  events.Reset();
}

TEST(Lifecycle, TheKindsOfIdsDoNotMeet) {
  AppEvents& events = AppEvents::Get();
  events.Reset();
  events.SetSink(TestSink());
  int drops = 0;
  AppEventCallback callback;
  callback.data = &drops;
  callback.call = [](void* /* data */, const AppEventPayload&) {};
  callback.drop = [](void* data) { ++*static_cast<int*>(data); };
  const uint64_t subscription = events.Subscribe(kAppEventAll, callback);
  const uint64_t ask = events.OpenAsk();
  // The kind of the word is the table it names (1707): the subscriptions of the
  // hub and its asks are two kinds, and the words of HostService another.
  EXPECT_EQ(IdKindOf(subscription), IdKind::kAppEvent);
  EXPECT_EQ(IdKindOf(ask), IdKind::kAsk);
  const uint64_t host_id = AllocId(IdKind::kCall);
  // A word of another kind names nothing here: the `off` of a window cannot
  // end an app subscription. The other direction is a no-op too: a window
  // `off` with an app id names no call, no subscription and no message.
  events.Unsubscribe(host_id);
  HostService::Get().Unsubscribe(0, subscription);
  EXPECT_TRUE(events.HasSubscriber(AppEventKind::kBeforeQuit));
  events.Unsubscribe(subscription);
  EXPECT_EQ(drops, 1);
  events.Reset();
}

TEST(Lifecycle, ResetDropsEverySubscription) {
  AppEvents& events = AppEvents::Get();
  events.Reset();
  events.SetSink(TestSink());
  int drops = 0;
  AppEventCallback callback;
  callback.data = &drops;
  callback.call = [](void* /* data */, const AppEventPayload&) {};
  callback.drop = [](void* data) { ++*static_cast<int*>(data); };
  ASSERT_NE(events.Subscribe(AppEventBit(AppEventKind::kBeforeQuit), callback),
            0u);
  ASSERT_NE(events.Subscribe(AppEventBit(AppEventKind::kError), callback), 0u);
  // The reset drops what it forgets, once each, as ClearSink does.
  events.Reset();
  EXPECT_EQ(drops, 2);
  EXPECT_FALSE(events.HasSubscriber(AppEventKind::kBeforeQuit));
  EXPECT_FALSE(events.HasSubscriber(AppEventKind::kError));
}

}  // namespace
}  // namespace web0
