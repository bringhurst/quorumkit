// A froze the fee book at 7. Can the worker publish those bytes after
// A applied 2, or through a new voter at exactly the old position?
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <future>

#include "endpoint.hpp"

namespace quorumkit::raft::peer {
namespace {

using Reason = Deferred::Reason;
constexpr CaptureProfile kBook{8, 256, 4096, 4096};
constexpr uint64_t kMib = 1024 * 1024;

CaptureRequest Routine(TimeMs deadline) {
  return {{.max_log_entries = 2}, SnapshotCheck::kRoutine, kBook, 0, deadline, 2 * kMib};
}

void Refuses(CaptureAdmission result, Reason reason) { assert(std::get<Deferred>(result).reason == reason); }

void Retry() {
  CaptureRetry retry;
  TimeMs now = 20;
  for (TimeMs delay : {250, 500, 1000, 2000, 4000, 8000, 16000, 30000, 30000}) {
    retry.Full(2, now);
    const auto wait = retry.Check(2, now + delay - 1).value();
    assert(wait.reason == Reason::kBackoff && wait.retry_ms == now + delay);
    now += delay;
    assert(!retry.Check(2, now));
  }

  // A new cut starts over, even when the previous alarm did not fit.
  retry.Full(2, UINT64_MAX - 251);
  assert(retry.Check(2, UINT64_MAX)->reason == Reason::kClockLimit);
  assert(!retry.Check(3, UINT64_MAX - 250));
  retry.Full(3, UINT64_MAX - 250);
  assert(retry.Check(3, UINT64_MAX - 1)->retry_ms == UINT64_MAX);
  assert(!retry.Check(3, UINT64_MAX));
}

void Space() {
  // Both maximum voter lists and the name fields must fit. Count the
  // four-byte file framing before rounding to the volume's block size.
  const CaptureProfile full{64 * kMib, 80 * kMib, 4096, 4096};
  const auto image = 5 + 2 * 260 + 16 + 2 * (4 + 512 * 260) + 4 + 64 * kMib + 4;
  const auto need = full.Cost().value();
  assert(need.memory_bytes == 80 * kMib + 2 * image);
  assert(need.staging_bytes == ((image + 4 + 4095) / 4096) * 4096);
  assert(need.growth_bytes == 4096);
  for (const auto invalid :
       {CaptureProfile{64 * kMib + 1, 80 * kMib, 0, 1}, CaptureProfile{1, 0, 0, 1}, CaptureProfile{0, 0, 0, 0},
        CaptureProfile{1, UINT64_MAX, 0, 1}, CaptureProfile{0, 1, UINT64_MAX, 1}}) {
    assert(!invalid.Cost());
  }
}

void SaveBook(const std::filesystem::path& path) {
  Endpoint a({"fees", "a", {{"a"}, {}}}, {}, path, true, "total/1", 0);
  const auto now = a.driver().NextDeadline().value();
  assert(!a.driver().Tick(now));
  const auto need = kBook.Cost().value();
  const CapturePool pool({1, need.memory_bytes, need.staging_bytes, 4096});
  auto request = Routine(now + 100);
  const auto check = [&] { return a.ReserveCapture(pool, now, request); };
  const auto reserve = [&] { return std::get<CaptureLease>(check()); };
  assert(std::get<SnapshotPlan>(check()).action == SnapshotPlan::Action::kWait);
  request.minimum = 2;
  Refuses(check(), Reason::kBehind);

  ReplicaView view;
  assert(!a.driver().GetView(view) && view.leader_ready);
  LogPosition fee;
  assert(!a.driver().Submit(now, view.term, "7", fee));
  Refuses(check(), Reason::kRunning);
  assert(a.TakeUpdates().at(0).data == "7");
  request.free_bytes = need.staging_bytes + need.growth_bytes + 4096 - 1;
  Refuses(check(), Reason::kReserve);
  ++*request.free_bytes;

  {
    const auto job = reserve();
    assert(job.Limit() == 8 && job.Deadline() == now + 100);
    assert(job.Plan().usage.applied == fee.index && job.Plan().action == SnapshotPlan::Action::kEntries);
    Refuses(check(), Reason::kRunning);
    // Switching pools cannot create a second capture on the same voter.
    Refuses(a.ReserveCapture(CapturePool({2, kMib, kMib, 4096}), now, request), Reason::kRunning);
  }
  assert(!a.Saves().Latest());
  auto large = reserve();
  assert(a.PublishCapture(now, std::move(large), "123456789") == std::errc::message_size);
  assert(a.PublishCapture(now, std::move(large), "7") == std::errc::invalid_argument);
  assert(a.PublishCapture(now - 1, reserve(), "7") == std::errc::invalid_argument);
  assert(a.PublishCapture(now + 100, reserve(), "7") == std::errc::timed_out);
  assert(!a.Saves().Latest());

  // Hold just the ticket and the frozen value on a worker. The driver
  // stays on the owner and can apply the next fee before encoding ends.
  std::promise<void> resume;
  auto worker = std::async(std::launch::async, [job = reserve(), wait = resume.get_future()]() mutable {
    wait.wait();
    return std::pair{std::move(job), std::string_view("7")};
  });
  assert(!a.driver().Submit(now, view.term, "2", fee));
  assert(a.TakeUpdates().at(0).data == "2");
  Refuses(check(), Reason::kRunning);
  resume.set_value();
  auto [frozen, state] = worker.get();
  assert(a.PublishCapture(now, std::move(frozen), state) == std::errc::operation_canceled);
  assert(!a.PinSnapshot(1));
  assert(!a.PublishCapture(now, reserve(), "9"));
  assert(a.PinSnapshot(3)->view.state == "9");
  const auto covered = std::get<SnapshotPlan>(check());
  assert(covered.usage.snapshot.index == 3 && covered.action == SnapshotPlan::Action::kUnchanged);
  assert(a.Saves().Take().count == 1);
}

// Two manual callers can join a running capture. A later fee changes
// the required prefix. Keep its request after the encoder returns.
void Waiting() {
  using Place = CaptureInterest::Place;
  Endpoint a({"fees", "a", {{"a"}, {}}}, {}, "", true, "total/1", 0);
  const auto now = a.driver().NextDeadline().value();
  assert(!a.driver().Tick(now));
  ReplicaView view;
  assert(!a.driver().GetView(view) && view.leader_ready);
  LogPosition fee;
  assert(!a.driver().Submit(now, view.term, "7", fee));
  CaptureInterest answer{};
  assert(a.RequestCapture(now, 0, answer) == std::errc::operation_in_progress);
  assert(a.TakeUpdates().at(0).position.index == 2);

  const auto ask = [&](uint64_t minimum, Place place, uint64_t wanted) {
    CaptureInterest result;
    assert(!a.RequestCapture(now, minimum, result));
    assert(result.place == place && result.wanted == wanted);
    return result;
  };
  const CapturePool pool({1, kMib, kMib, 4096});
  auto request = Routine(now + 100);
  const auto reserve = [&] { return std::get<CaptureLease>(a.ReserveCapture(pool, now, request)); };
  auto current = reserve();
  const auto bob = ask(0, Place::kJoin, 2);
  assert(bob.target == 2 && !bob.base.index);
  assert(ask(1, Place::kJoin, 2).target == 1);
  assert(ask(3, Place::kBehind, 2).target == 3);
  assert(a.RequestCapture(now, INT64_MAX, answer) == std::errc::invalid_argument);

  assert(!a.driver().Submit(now, view.term, "2", fee));
  assert(a.TakeUpdates().at(0).position.index == 3);
  // The routine threshold fired during encoding. Checking Bob's lower
  // minimum again must leave the new request in the single waiting slot.
  Refuses(a.ReserveCapture(pool, now, request), Reason::kRunning);
  assert(!ask(bob.target, Place::kDefer, 3).base.index);
  for (int i = 0; i < 100; ++i) {
    assert(ask(1, Place::kDefer, 3).target == 1);
  }

  auto buffers = current.KeepCredit();
  assert(a.PublishCapture(now, std::move(current), "7") == std::errc::operation_canceled);
  // Nobody can join a spent job. A new job still needs the encoder's
  // memory. The admission check can refuse until those buffers go away.
  const auto retry = ask(bob.target, Place::kReady, 3);
  request.minimum = retry.wanted;
  Refuses(a.ReserveCapture(pool, now, request), Reason::kRunning);
  buffers.reset();
  request.free_bytes = 4096;
  Refuses(a.ReserveCapture(pool, now, request), Reason::kReserve);
  assert(!ask(bob.target, Place::kReady, 3).base.index);

  request.free_bytes = kMib;
  auto next = reserve();
  assert(ask(3, Place::kJoin, 3).target == 3);
  assert(!a.PublishCapture(now, std::move(next), "9"));
  const auto done = ask(bob.target, Place::kCovered, 0);
  assert(done.base.term == fee.term && done.base.index == fee.index);
  assert(ask(3, Place::kCovered, 0).base.index == 3);
  assert(a.Saves().Take().count == 1);
}

// The age alarm falls during encoding. The save belongs to the entry
// trigger that reserved the worker before that alarm.
void OriginalTrigger() {
  Endpoint a({"fees", "a", {{"a"}, {}}}, {}, "", true, "total/1", 0);
  const auto now = a.driver().NextDeadline().value();
  assert(!a.driver().Tick(now));
  ReplicaView view;
  assert(!a.driver().GetView(view) && view.leader_ready);
  LogPosition fee;
  assert(!a.driver().Submit(now, view.term, "7", fee));
  assert(a.TakeUpdates().at(0).position.index == fee.index);

  const CapturePool pool({1, kMib, kMib, 4096});
  auto request = Routine(now + 100);
  request.policy.max_age_ms = 10;
  auto writer = std::get<CaptureLease>(a.ReserveCapture(pool, now, request));
  assert(writer.Plan().action == SnapshotPlan::Action::kEntries);
  SnapshotPlan later;
  assert(!a.driver().PlanSnapshot(now + 10, request.policy, request.check, later));
  assert(later.action == SnapshotPlan::Action::kAge);
  assert(!a.PublishCapture(now + 10, std::move(writer), "7"));
  assert(a.Saves().Latest()->trigger == SnapshotPlan::Action::kEntries);
  assert(a.Saves().Take().records[0].trigger == SnapshotPlan::Action::kEntries);
}

void SamePosition() {
  Endpoint b({"fees", "b", {{"a", "b"}, {}}}, {}, "", true, "total/1", 0);
  protocol::AppendHeader call{
      .route = {.group = "fees", .from = "a", .to = "b"}, .term = 2, .previous = {}, .leader_commit = 1};
  const LogEntryView entry{.term = 2, .kind = EntryKind::kData, .data = "7"};
  protocol::AppendResponse reply;
  assert(!b.driver().ReceiveAppend(1, call, {&entry, 1}, reply) && reply.success);
  assert(b.TakeUpdates().at(0).position.index == 1);

  auto request = Routine(100);
  request.check = SnapshotCheck::kManual;
  const CapturePool pool({1, kMib, kMib, 4096});
  auto old = std::get<CaptureLease>(b.ReserveCapture(pool, 1, request));
  CaptureInterest waiting;
  assert(!b.RequestCapture(1, 1, waiting) && waiting.place == CaptureInterest::Place::kJoin);
  assert(!b.RequestCapture(100, 1, waiting) && waiting.place == CaptureInterest::Place::kReady);
  b.Restart(2);
  // A new owner starts with no requests from the previous open.
  assert(!b.RequestCapture(2, 1, waiting) && waiting.place == CaptureInterest::Place::kBehind && !waiting.wanted);
  call.previous = {2, 1};
  assert(!b.driver().ReceiveAppend(3, call, {}, reply) && reply.success);
  assert(b.TakeUpdates().at(0).position.index == 1);

  // The old worker owns the slot until it returns. Its completion
  // cannot publish through the new driver or start any new storage work.
  Refuses(b.ReserveCapture(pool, 3, request), Reason::kFull);
  assert(b.PublishCapture(3, std::move(old), "7") == std::errc::invalid_argument);
  assert(!b.Saves().Latest());
  auto current = std::get<CaptureLease>(b.ReserveCapture(pool, 4, request));
  assert(!b.PublishCapture(4, std::move(current), "7"));
  assert(b.Saves().Latest()->cut.index == 1);
}

}  // namespace
}  // namespace quorumkit::raft::peer

int main() {
  using namespace quorumkit::raft::peer;
  char directory[] = "/tmp/qk-capture-lease.XXXXXX";
  assert(mkdtemp(directory));
  Space();
  Retry();
  SaveBook(directory);
  std::filesystem::remove_all(directory);
  Waiting();
  OriginalTrigger();
  SamePosition();
}
