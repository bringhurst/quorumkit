// A has saved the book at 7 and applied Bob's next fee of 2. Fail
// publication of 9. Can A keep using the earlier image on this open?
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>

#include "endpoint.hpp"
#include "quorumkit/raft/capture.hpp"

namespace quorumkit::raft::peer {
namespace {

namespace fs = std::filesystem;
constexpr auto kFirst = "7/41:7";
constexpr auto kNext = "9/41:7/42:9";

enum class Fault { kClose, kBeforeRename, kAfterRename, kSync, kLogSync };

std::error_code Fail(Endpoint& voter, TimeMs now, const fs::path& root, Fault fault) {
  if (fault == Fault::kClose) {
    assert(setenv("QUORUMKIT_FAIL_PAYLOAD_CLOSE", (root / "image.quorumkit.tmp").c_str(), 1) == 0);
  } else if (fault == Fault::kSync || fault == Fault::kLogSync) {
    const auto directory = fault == Fault::kSync ? root : root / "log";
    assert(setenv("QUORUMKIT_FAIL_DIRECTORY_SYNC", directory.c_str(), 1) == 0);
  } else {
    assert(setenv("QUORUMKIT_RENAME_IO_ERROR", root.c_str(), 1) == 0);
    if (fault == Fault::kAfterRename) assert(setenv("QUORUMKIT_ERROR_AFTER_RENAME", "1", 1) == 0);
  }

  std::error_code error;
  try {
    error = voter.SaveSnapshot(now, kNext);
    assert(fault == Fault::kLogSync && error);
  } catch (const ImageWriteError& failure) {
    assert(fault != Fault::kLogSync);
    error = failure.error;
  }
  for (const auto* name : {"QUORUMKIT_FAIL_PAYLOAD_CLOSE", "QUORUMKIT_FAIL_DIRECTORY_SYNC", "QUORUMKIT_RENAME_IO_ERROR",
                           "QUORUMKIT_ERROR_AFTER_RENAME"}) {
    assert(unsetenv(name) == 0);
  }
  return error;
}

void Reopen(const fs::path& path, bool moved) {
  Endpoint a({"fees", "a", {}}, {}, path, false, "book/1", 0);
  const auto* saved = a.Pending();
  assert(saved && saved->State() == (moved ? kNext : kFirst));
  assert(a.Prepared(0, saved->ticket).empty());
  const auto activation = a.TakeUpdates();
  assert(activation.size() == 1 && activation.front().kind == Update::Kind::kSnapshot);
  assert(activation.front().position.index == (moved ? 3u : 2u));

  // A fresh election commits the suffix. A restored fee must never be
  // applied a second time even though its entry survived publication.
  assert(!a.driver().Tick(a.driver().NextDeadline().value()));
  const auto entries = a.TakeUpdates();
  assert(entries.size() == (moved ? 0u : 1u));
  if (!moved) assert(entries.front().position.index == 3 && entries.front().data == "42:2");
}

void CheckSaves(Endpoint& voter, TimeMs now, Fault fault, SaveBatch batch, bool stalled) {
  // The full batch dropped two refusals and the failed save. The last
  // event still tells the operator which step needs a fresh open.
  assert(batch.count == 16 && batch.dropped == (stalled ? 3u : 0u));
  const auto& first = batch.records.front();
  assert(first.result == SaveResult::kSaved && first.owner_ms == now && first.cut.index == 2);
  assert(first.state_bytes == std::string_view(kFirst).size() && first.image_bytes > first.state_bytes);
  assert(first.elapsed_ns >= first.encode_ns + first.publish_ns);
  for (size_t i = 1; i < batch.count; ++i) {
    const auto& refused = batch.records[i];
    assert(refused.result == SaveResult::kRefused && !refused.cut.index);
    assert(!refused.image_bytes && !refused.encode_ns && !refused.publish_ns);
  }

  if (!stalled) {
    const auto rest = voter.Saves().Take();
    assert(rest.count == 3 && !rest.dropped);
    assert(rest.records[0].result == SaveResult::kRefused && rest.records[1].result == SaveResult::kRefused);
    assert(rest.records[2].result == voter.Saves().Latest().value().result);
  }

  const auto empty = voter.Saves().Take();
  assert(!empty.count && !empty.dropped);
  const auto failed = voter.Saves().Latest().value();
  assert(failed.cut.index == 3 && failed.cut.term == first.cut.term && failed.owner_ms == now);
  assert(failed.state_bytes == std::string_view(kNext).size() && failed.image_bytes > first.image_bytes);
  assert(failed.elapsed_ns >= failed.encode_ns + failed.publish_ns);
  if (fault == Fault::kClose) {
    assert(failed.result == SaveResult::kUnchanged);
  } else if (fault == Fault::kLogSync) {
    assert(failed.result == SaveResult::kPublishedIncomplete);
  } else {
    assert(failed.result == SaveResult::kUncertain);
  }
}

// A fresh allowance can be stale before the first write. Fill the
// volume on either side of rename and check the same ENOSPC twice.
void FullStage(bool renamed, bool retry) {
  auto path = (fs::temp_directory_path() / "quorumkit-full.XXXXXX").string();
  assert(mkdtemp(path.data()));
  {
    Endpoint a({"fees", "a", {{"a"}, {}}}, {}, path, true, "book/1", 0);
    auto now = a.driver().NextDeadline().value();
    assert(!a.driver().Tick(now));
    ReplicaView view;
    assert(!a.driver().GetView(view) && view.leader_ready);
    LogPosition fee;
    assert(!a.driver().Submit(now, view.term, "41:7", fee));
    assert(a.TakeUpdates().at(0).position.index == 2 && !a.SaveSnapshot(now, kFirst));
    assert(!a.driver().Submit(now, view.term, "42:2", fee));
    assert(a.TakeUpdates().at(0).position.index == 3);

    const CapturePool pool({1, 1 << 20, 1 << 20, 4096});
    CaptureRequest request{
        {.max_log_entries = 1}, SnapshotCheck::kRoutine, {32, 256, 4096, 4096}, 3, now + 100000, 1 << 20};
    const auto reserve = [&] { return a.ReserveCapture(pool, now, request); };
    const auto root = fs::path(path) / "quorumkit";
    const auto full = renamed ? root : root / "image.quorumkit.tmp";
    const char* fault = renamed ? "QUORUMKIT_FULL_AT_SYNC" : "QUORUMKIT_FULL_AT_CLOSE";
    assert(setenv(fault, full.c_str(), 1) == 0);
    const auto publish = [&] { return a.PublishCapture(now, std::get<CaptureLease>(reserve()), kNext); };
    if (renamed) {
      try {
        (void)publish();
        assert(false);
      } catch (const ImageWriteError& failure) {
        assert(failure.error == std::errc::no_space_on_device);
      }
      assert(a.Saves().Latest()->result == SaveResult::kUncertain);
      assert(a.driver().GetView(view));
    } else {
      assert(publish() == std::errc::no_space_on_device);
      assert(a.Saves().Latest()->result == SaveResult::kUnchanged);
      assert(!a.driver().GetView(view) && view.applied == 3 && view.snapshot.index == 2);
      assert(a.PinSnapshot(2)->view.state == kFirst);
    }
    if (retry) {
      // The clock keeps running. Visits before the alarm do not call
      // the writer. A second failure doubles the next delay.
      const auto wait = std::get<Deferred>(reserve());
      assert(wait.reason == Deferred::Reason::kBackoff && wait.retry_ms == now + 250);
      assert(!a.driver().Tick(now + 249));
      now += 249;
      assert(std::get<Deferred>(reserve()).retry_ms == now + 1);
      assert(a.Saves().Take().count == 2);
      ++now;
      assert(publish() == std::errc::no_space_on_device);
      assert(std::get<Deferred>(reserve()).retry_ms == now + 500);
      now += 500;
    }
    assert(unsetenv(fault) == 0);
    if (retry) {
      // Check the volume again. Reaching the deadline grants no space.
      request.free_bytes = 4096;
      assert(std::get<Deferred>(reserve()).reason == Deferred::Reason::kReserve);
      request.free_bytes = 1 << 20;
      assert(!publish());
      const auto batch = a.Saves().Take();
      assert(batch.count == 2 && batch.records[0].result == SaveResult::kUnchanged);
      assert(batch.records[1].result == SaveResult::kSaved && batch.records[1].cut.index == 3);
      assert(a.PinSnapshot(3)->view.state == kNext);
    }
  }
  Reopen(path, renamed || retry);
  Reopen(path, renamed || retry);
  fs::remove_all(path);
}

// Exercise the public C entry points through the owning C++ ticket.
// Only a private failure may reach a caller as Busy.
void FullWriter(bool renamed) {
  auto path = (fs::temp_directory_path() / "quorumkit-writer.XXXXXX").string();
  assert(mkdtemp(path.data()));
  {
    auto apply = [](AppliedData) {};
    auto prepare = [](AppliedData) { return [] {}; };
    Peer::Options options{"fees", "a", path, apply, prepare, "book/1"};
    auto a = Peer::Create(options, {"a"}, 0);
    auto now = a.GetStatus().deadline_ms;
    a.Tick(now);
    const auto first = a.Propose(a.GetStatus().term, "41:7", now);
    const SnapshotPool pool({1, 1 << 20, 1 << 20, 4096});
    const SnapshotPool::Request request{{}, SnapshotCheck::kManual, 32, 256, 4096, 4096, now + 500, 1 << 20};
    const auto reserve = [&] { return pool.Reserve(a, request, now); };

    const auto root = fs::path(path) / "quorumkit";
    const char* fault = renamed ? "QUORUMKIT_FULL_AT_SYNC" : "QUORUMKIT_FULL_AT_CLOSE";
    const auto full = renamed ? root : root / "image.quorumkit.tmp";
    assert(setenv(fault, full.c_str(), 1) == 0);
    try {
      auto job = std::get<SnapshotPool::Ticket>(reserve());
      (void)job.Publish(a, kFirst, now);
      assert(false);
    } catch (const Peer::Busy&) {
      assert(!renamed);
    } catch (const Peer::Stopped&) {
      assert(renamed);
    }
    assert(unsetenv(fault) == 0);
    const auto view = a.GetDiagnostics();
    assert(view.stopped == renamed && view.last_update.value().index == first.index);
    assert(a.LatestSnapshotSave().value().result ==
           (renamed ? Peer::SaveResult::kUncertain : Peer::SaveResult::kUnchanged));
    if (!renamed) {
      const auto wait = std::get<SnapshotPool::Skipped>(reserve());
      assert(wait.reason == SnapshotPool::Reason::kBackoff && wait.retry_ms == now + 250);
      const auto later = a.Propose(first.term, "42:2", now + 1);
      now = *wait.retry_ms;
      auto job = std::get<SnapshotPool::Ticket>(reserve());
      assert(job.Publish(a, kNext, now).value().index == later.index);
      assert(a.TakeSnapshotSaves().records.size() == 2);
    }
  }
  fs::remove_all(path);
}

void Check(Fault fault, bool stalled) {
  auto path = (fs::temp_directory_path() / "quorumkit-image.XXXXXX").string();
  assert(mkdtemp(path.data()));
  {
    Endpoint a({"fees", "a", {{"a"}, {}}}, {}, path, true, "book/1", 0);
    const auto now = a.driver().NextDeadline().value();
    assert(!a.driver().Tick(now));
    ReplicaView view;
    assert(!a.driver().GetView(view) && view.leader_ready);
    LogPosition fee;
    assert(!a.driver().Submit(now, view.term, "41:7", fee));
    assert(a.TakeUpdates().at(0).position.index == 2 && !a.SaveSnapshot(now, kFirst));

    SaveBatch batch;
    for (int i = 0; i < 17; ++i) {
      assert(a.SaveSnapshot(now, kFirst) == std::errc::invalid_argument);
      if (i == 14 && !stalled) batch = a.Saves().Take();
    }

    assert(!a.driver().Submit(now, view.term, "42:2", fee));
    assert(a.TakeUpdates().at(0).position.index == 3);
    assert(Fail(a, now, fs::path(path) / "quorumkit", fault) == std::errc::io_error);
    if (stalled) batch = a.Saves().Take();
    CheckSaves(a, now, fault, batch, stalled);

    if (fault == Fault::kClose) {
      // The private file never reached rename. The previous cut still
      // names a usable image and both fees remain applied.
      assert(!a.driver().GetView(view) && view.snapshot.index == 2 && view.applied == 3);
      const auto saved = a.PinSnapshot(2);
      assert(saved && saved->view.state == kFirst && !a.PinSnapshot(3));
    } else {
      assert(a.driver().GetView(view));
      assert(a.driver().Tick(now));
    }

    if (fault != Fault::kClose && fault != Fault::kLogSync) {
      // Replacing the driver under the same lease skips the directory
      // sync at open. An uncertain result needs a new storage session.
      try {
        a.Restart(now);
        assert(false);
      } catch (const std::system_error& error) {
        assert(error.code() == std::errc::io_error);
      }
    }
  }

  const bool moved = fault == Fault::kAfterRename || fault == Fault::kSync || fault == Fault::kLogSync;
  Reopen(path, moved);
  Reopen(path, moved);
  fs::remove_all(path);
}

}  // namespace
}  // namespace quorumkit::raft::peer

int main() {
  using namespace quorumkit::raft::peer;
  FullStage(false, false);
  FullStage(false, true);
  FullStage(true, false);
  FullWriter(false);
  FullWriter(true);
  for (auto fault : {Fault::kClose, Fault::kBeforeRename, Fault::kAfterRename, Fault::kSync, Fault::kLogSync}) {
    Check(fault, false);
    Check(fault, true);
  }
}
