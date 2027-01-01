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
  b.Restart(2);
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
  SaveBook(directory);
  std::filesystem::remove_all(directory);
  SamePosition();
}
