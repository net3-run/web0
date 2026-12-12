// The handle table on its own: the word of a handle, the borrows of one call and
// the close of a context, without an isolate to hold a value in.

#include "testing/gtest/include/gtest/gtest.h"
#include "web0/plugin/buffer.h"
#include "web0/plugin/handle.h"

namespace web0 {
namespace {

TEST(Handle, AWordCarriesTheSlotAndTheGeneration) {
  const uint64_t generation =
      0x1234'5678'9abcULL & HandleSlotTable::kGenerationMask;
  const uint64_t handle = PackHandle(0, generation);
  EXPECT_NE(handle, 0u);
  EXPECT_EQ(HandleSlotTable::SlotOf(handle), 0u);
  EXPECT_EQ(HandleSlotTable::GenerationOf(handle), generation);

  // The greatest slot of a table, and one past it: the word holds the slot and
  // the generation, and a slot past the bits wraps onto no handle.
  const uint64_t last = PackHandle(HandleSlotTable::kMaxSlot, generation);
  EXPECT_EQ(HandleSlotTable::SlotOf(last), HandleSlotTable::kMaxSlot);
  EXPECT_TRUE(HandleSlotTable::Is(last, HandleSlotTable::kMaxSlot + 1,
                                  HandleSlotTable::kMaxSlot, generation));
  EXPECT_EQ(HandleSlotTable::SlotOf(
                PackHandle(HandleSlotTable::kMaxSlot + 1, generation)),
            HandleSlotTable::kNoSlot);

  // 0 is no handle, and no slot comes of it.
  EXPECT_EQ(HandleSlotTable::SlotOf(0), HandleSlotTable::kNoSlot);
  EXPECT_FALSE(HandleSlotTable::Is(0, 1, 0, 0));

  // The entry of a table answers to the handle of its slot and generation only.
  EXPECT_TRUE(HandleSlotTable::Is(handle, 1, 0, generation));
  EXPECT_FALSE(HandleSlotTable::Is(handle, 0, 0, generation));
  EXPECT_FALSE(HandleSlotTable::Is(handle, 1, 1, generation));
  EXPECT_FALSE(HandleSlotTable::Is(handle, 1, 0, NextGeneration(generation)));
}

TEST(Handle, TheGenerationOfASlotMovesOn) {
  const uint64_t before = PackHandle(3, HandleSlotTable::kGenerationMask);
  EXPECT_TRUE(
      HandleSlotTable::Is(before, 8, 3, HandleSlotTable::kGenerationMask));
  // The generation after the last of the word is 0: no handle of the one before
  // names the entry with it.
  EXPECT_EQ(NextGeneration(HandleSlotTable::kGenerationMask), 0u);
  EXPECT_FALSE(HandleSlotTable::Is(
      before, 8, 3, NextGeneration(HandleSlotTable::kGenerationMask)));
}

TEST(SlotTable, ASlotThatComesBackCarriesAnotherGeneration) {
  using TokenTable = SlotTable<int, 2>;
  TokenTable table;
  const uint64_t first = table.Add(1);
  ASSERT_NE(first, 0u);
  EXPECT_EQ(table.Get(first)->value, 1);
  EXPECT_TRUE(table.Release(first));
  EXPECT_EQ(table.Get(first), nullptr);
  // The slot comes back with a generation no word of the value before names.
  const uint64_t second = table.Add(2);
  ASSERT_NE(second, 0u);
  EXPECT_NE(TokenTable::GenerationOf(first), TokenTable::GenerationOf(second));
  EXPECT_EQ(table.Get(second)->value, 2);
  EXPECT_EQ(table.Get(first), nullptr);
  // The take moves the value out and lets the slot go.
  int value = 0;
  EXPECT_TRUE(table.Take(second, &value));
  EXPECT_EQ(value, 2);
  EXPECT_EQ(table.Get(second), nullptr);
  EXPECT_FALSE(table.Take(first, &value));
}

TEST(SlotTable, TheGenerationsOfATableComeFromItsSeed) {
  using TokenTable = SlotTable<int, 2>;
  // A table seeded the same way names the same generations: a new slot costs
  // the sequence of the table, not a call of the entropy of the process.
  TokenTable first(7);
  TokenTable second(7);
  const uint64_t a = first.Add(1);
  const uint64_t b = second.Add(1);
  ASSERT_NE(a, 0u);
  ASSERT_NE(b, 0u);
  EXPECT_EQ(TokenTable::GenerationOf(a), TokenTable::GenerationOf(b));
  EXPECT_EQ(TokenTable::GenerationOf(first.Add(2)),
            TokenTable::GenerationOf(second.Add(2)));
  // Another seed names another sequence.
  TokenTable other(8);
  EXPECT_NE(TokenTable::GenerationOf(a),
            TokenTable::GenerationOf(other.Add(1)));
  // A slot that comes back moves on in its own sequence, and the word before
  // it names no value.
  ASSERT_TRUE(first.Release(a));
  const uint64_t again = first.Add(3);
  EXPECT_EQ(TokenTable::SlotOf(again), TokenTable::SlotOf(a));
  EXPECT_EQ(TokenTable::GenerationOf(again),
            TokenTable::NextGeneration(TokenTable::GenerationOf(a)));
  EXPECT_EQ(first.Get(a), nullptr);
}

TEST(SlotTable, ClearDropsEveryLiveValueOnce) {
  SlotTable<int, 2> table;
  ASSERT_NE(table.Add(1), 0u);
  ASSERT_NE(table.Add(2), 0u);
  ASSERT_TRUE(table.Release(table.Add(3)));
  int dropped = 0;
  table.Clear([&dropped](int&) { ++dropped; });
  EXPECT_EQ(dropped, 2);
  EXPECT_EQ(table.size(), 0u);
}

TEST(SlotTable, AFullTableRefusesTheNextValue) {
  SlotTable<int, 2> table;
  // Three slots of two bits (the slot plus its 1), and no fourth.
  const uint64_t first = table.Add(1);
  ASSERT_NE(first, 0u);
  ASSERT_NE(table.Add(2), 0u);
  ASSERT_NE(table.Add(3), 0u);
  EXPECT_EQ(table.Add(4), 0u);
  // A slot that leaves makes room for one more.
  EXPECT_TRUE(table.Release(first));
  EXPECT_NE(table.Add(4), 0u);
}

TEST(Handle, TheBorrowsOfOneCallGoBackWithIt) {
  PluginHandle table(nullptr);
  int value = 0;
  HandleSlot* slot = table.AddSlot(HandleSlot::Kind::kResource, nullptr, &value,
                                   0, nullptr);

  void* out = nullptr;
  const size_t mark = table.EnterCall();
  EXPECT_EQ(table.Borrow(*slot, /* exclusive= */ false, &out), WEB0_PL_OK);
  EXPECT_EQ(out, &value);
  EXPECT_EQ(table.Borrow(*slot, /* exclusive= */ false, &out), WEB0_PL_OK);
  EXPECT_EQ(slot->shared, 2);
  // An exclusive borrow would alias the shared ones, and a value the call
  // borrows is no value to take.
  EXPECT_EQ(table.Borrow(*slot, /* exclusive= */ true, &out),
            WEB0_PL_ERR_BORROW);
  EXPECT_EQ(table.Take(*slot, &out), WEB0_PL_ERR_BORROW);
  table.LeaveCall(mark);
  EXPECT_EQ(slot->shared, 0);

  // The exclusive borrow of the next call is alone.
  const size_t next = table.EnterCall();
  EXPECT_EQ(table.Borrow(*slot, /* exclusive= */ true, &out), WEB0_PL_OK);
  EXPECT_TRUE(slot->exclusive);
  EXPECT_EQ(table.Borrow(*slot, /* exclusive= */ false, &out),
            WEB0_PL_ERR_BORROW);
  table.LeaveCall(next);
  EXPECT_FALSE(slot->exclusive);
}

TEST(Handle, ATakenValueIsClosedForTheCallsAfter) {
  PluginHandle table(nullptr);
  int value = 0;
  HandleSlot* slot = table.AddSlot(HandleSlot::Kind::kResource, nullptr, &value,
                                   0, nullptr);
  void* out = nullptr;
  EXPECT_EQ(table.Take(*slot, &out), WEB0_PL_OK);
  EXPECT_EQ(out, &value);
  EXPECT_EQ(slot->data, nullptr);
  // A second take of the same slot, and a borrow of it, are closed.
  EXPECT_EQ(table.Take(*slot, &out), WEB0_PL_ERR_CLOSED);
  EXPECT_EQ(table.Borrow(*slot, /* exclusive= */ false, &out),
            WEB0_PL_ERR_CLOSED);

  // A closure is no resource to take or borrow.
  HandleSlot* closure = table.AddSlot(HandleSlot::Kind::kClosure, nullptr,
                                      nullptr, 0, nullptr);
  EXPECT_EQ(table.Take(*closure, &out), WEB0_PL_ERR_CLOSED);
  EXPECT_EQ(table.Borrow(*closure, /* exclusive= */ false, &out),
            WEB0_PL_ERR_CLOSED);
}

TEST(Handle, AClosedSlotNamesNoValue) {
  PluginHandle table(nullptr);
  int value = 0;
  HandleSlot* slot = table.AddSlot(HandleSlot::Kind::kResource, nullptr, &value,
                                   0, nullptr);
  slot->closed = true;
  void* out = nullptr;
  EXPECT_EQ(table.Borrow(*slot, /* exclusive= */ false, &out),
            WEB0_PL_ERR_CLOSED);
  EXPECT_EQ(table.Take(*slot, &out), WEB0_PL_ERR_CLOSED);
}

TEST(Handle, AValuePastTheCapIsRefusedBeforeV8) {
  PluginHandle table(nullptr);
  int value = 0;
  web0_pl_drop_t drop = [](void* data) { ++*static_cast<int*>(data); };
  // No context and no isolate: the bytes are the word of the plugin, and a value
  // past what a resource may report is refused before V8 is asked for anything.
  v8::Local<v8::Context> no_context;
  EXPECT_TRUE(table
                  .NewResource(no_context, &value, &value,
                               WEB0_PL_MAX_EXTERNAL_BYTES + 1, drop)
                  .IsEmpty());
  EXPECT_TRUE(
      table.NewResource(no_context, &value, nullptr, 0, drop).IsEmpty());
}

TEST(Buffer, TheBorrowsOfOneCallGoBackWithIt) {
  BufferTable table(nullptr);
  int first = 0;
  int second = 0;
  const size_t mark = table.EnterCall();
  // A store is borrowed shared any number of times, and a shared borrow is no
  // alias of the exclusive one.
  EXPECT_TRUE(table.Borrow(&first, /* exclusive= */ false));
  EXPECT_TRUE(table.Borrow(&first, /* exclusive= */ false));
  EXPECT_TRUE(table.Borrow(&second, /* exclusive= */ false));
  table.LeaveCall(mark);
  // The next call may borrow the store again, and a nested call of its own
  // takes and gives back its marks without touching the outer ones.
  const size_t outer = table.EnterCall();
  EXPECT_TRUE(table.Borrow(&first, /* exclusive= */ true));
  const size_t inner = table.EnterCall();
  EXPECT_TRUE(table.Borrow(&second, /* exclusive= */ true));
  table.LeaveCall(inner);
  // The inner call gave its own borrow back, and the one of the call around it
  // is still there.
  EXPECT_TRUE(table.Borrow(&second, /* exclusive= */ true));
  EXPECT_FALSE(table.Borrow(&first, /* exclusive= */ false));
  table.LeaveCall(outer);
  EXPECT_TRUE(table.Borrow(&first, /* exclusive= */ true));
}

TEST(Buffer, AStoreIsBorrowedSharedOrExclusivelyNeverBoth) {
  BufferTable table(nullptr);
  int store = 0;
  const size_t mark = table.EnterCall();
  // A read borrow and a write borrow of one store in one call: safe code would
  // hold `&[u8]` and `&mut [u8]` over the same bytes.
  EXPECT_TRUE(table.Borrow(&store, /* exclusive= */ false));
  EXPECT_FALSE(table.Borrow(&store, /* exclusive= */ true));
  table.LeaveCall(mark);
  const size_t next = table.EnterCall();
  EXPECT_TRUE(table.Borrow(&store, /* exclusive= */ true));
  EXPECT_FALSE(table.Borrow(&store, /* exclusive= */ false));
  EXPECT_FALSE(table.Borrow(&store, /* exclusive= */ true));
  table.LeaveCall(next);
  // The next call starts from no borrow at all.
  EXPECT_TRUE(table.Borrow(&store, /* exclusive= */ false));
}

TEST(Buffer, AClosedTableTakesNoBorrow) {
  BufferTable table(nullptr);
  int store = 0;
  table.Close();
  EXPECT_TRUE(table.is_closed());
  EXPECT_FALSE(table.Borrow(&store, /* exclusive= */ false));
  EXPECT_FALSE(table.Borrow(&store, /* exclusive= */ true));
  EXPECT_EQ(table.AcquireLive(), nullptr);
  uint8_t* data = nullptr;
  EXPECT_EQ(table.AddPending(nullptr, 0, &data), 0u);
}

TEST(Buffer, AnUnknownTokenNamesNothing) {
  BufferTable table(nullptr);
  uint8_t* data = nullptr;
  size_t len = 0;
  // No isolate: the table refuses a null store, as it refuses an unknown token.
  EXPECT_EQ(table.AddPending(nullptr, 0, &data), 0u);
  EXPECT_FALSE(table.PendingLen(0, &len));
  EXPECT_EQ(table.TakePending(0), nullptr);
  table.Abort(0);
  table.Unpin(0);
}

TEST(Handle, CloseDropsTheValueOnceAndKeepsTheSlot) {
  PluginHandle table(nullptr);
  int dropped = 0;
  HandleSlot* slot = table.AddSlot(
      HandleSlot::Kind::kResource, nullptr, &dropped, 0,
      [](void* data) { ++*static_cast<int*>(data); });

  table.Close(nullptr);
  EXPECT_EQ(dropped, 1);
  EXPECT_EQ(slot->data, nullptr);
  EXPECT_EQ(slot->owner, nullptr);
  EXPECT_TRUE(slot->closed);
  // A second close touches nothing.
  table.Close(nullptr);
  EXPECT_EQ(dropped, 1);
  // The slot of a value the table closed stays for the second pass of its
  // wrapper, wherever the object lives: the test frees the one it made.
  delete slot;
}

}  // namespace
}  // namespace web0
