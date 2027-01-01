// A has saved the book at 7 and applied Bob's next fee of 2. Fail
// publication of 9. Can A keep using the earlier image on this open?
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>

#include "endpoint.hpp"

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
  for (auto fault : {Fault::kClose, Fault::kBeforeRename, Fault::kAfterRename, Fault::kSync, Fault::kLogSync}) {
    Check(fault, false);
    Check(fault, true);
  }
}
