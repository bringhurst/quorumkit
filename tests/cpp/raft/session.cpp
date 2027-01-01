// A is sending the fee book at 7. A saves 9 and closes. Can a reader
// finish the old transfer? Use the same sequence on memory and files.
#include <unistd.h>

#include <array>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>

#include "endpoint.hpp"

namespace quorumkit::raft::peer {
namespace {

namespace fs = std::filesystem;

void CheckVote(const Storage& log) {
  TermVote saved;
  assert(!log.LoadTermVote(saved));
  assert(saved.term == 3 && saved.voted_for == "a");
}

void TwoImages(const fs::path& path) {
  ReplicaConfig config{"fees", "a", {{"a", "b", "c"}, {}}};
  auto session = Store::Open(path, true, config, "book/1");
  assert(!session->Pin() && !session->ImageBytes());
  auto log = session->OpenLog({});
  assert(log->FirstIndex() == 1 && log->LastIndex() == 0);
  assert(!log->SaveTermVote({3, "a"}));
  const std::array entries{LogEntryView{2, EntryKind::kNoOp}, LogEntryView{2, EntryKind::kData, "41:7"},
                           LogEntryView{3, EntryKind::kData, "42:2"}};
  assert(!log->ReplaceSuffix(0, entries));

  const SnapshotMetadata first{{2, 2}, config.initial_voters};
  const auto before = WriteImage("fees", "book/1", first, "7/41:7");
  const auto initial = session->Publish(before);
  assert(!initial.error && initial.published);
  assert(session->ImageBytes() == before.size());
  const auto refused = session->Publish({});
  assert(refused.error == std::errc::message_size && !refused.published);
  assert(session->ImageBytes() == before.size());
  auto reader = session->Pin();
  assert(reader && !log->CompactPrefix(3));
  log.reset();

  if (!path.empty()) {
    // The session owns the lease between driver instances. A second
    // spelling of the same directory cannot start a second writer.
    try {
      Store::Open(path / ".", false, config, "book/1");
      assert(false);
    } catch (const std::system_error& error) {
      assert(error.code() == std::errc::resource_unavailable_try_again);
    }
  }

  log = session->OpenLog(first.position);
  CheckVote(*log);
  LogEntry suffix;
  assert(log->FirstIndex() == 3 && log->LastIndex() == 3 && !log->Term(2));
  assert(!log->Read(3, suffix) && suffix.term == 3 && suffix.data == "42:2");

  const SnapshotMetadata second{{3, 3}, config.initial_voters};
  const auto after = WriteImage("fees", "book/1", second, "9/41:7/42:9");
  const auto next = session->Publish(after);
  assert(!next.error && next.published);
  assert(session->ImageBytes() == after.size());
  assert(!log->CompactPrefix(4));
  auto latest = session->Pin();
  assert(latest && *latest->record == after);
  log.reset();
  session.reset();

  // Neither reader borrows the session, the disk or the other reader.
  assert(reader->view.snapshot.position.term == 2 && reader->view.snapshot.position.index == 2);
  assert(reader->view.state == "7/41:7" && *reader->record == before);
  reader.reset();
  assert(latest->view.state == "9/41:7/42:9" && latest->view.snapshot.position.index == 3);
}

// A receipt for position four has a different term from the last
// entry. A planner must check the term at the requested index.
void AppendSuffix(const fs::path& path) {
  ReplicaConfig config{"fees", "a", {}};
  auto session = Store::Open(path, false, config, "book/1");
  auto log = session->OpenLog({3, 3});
  assert(!log->SaveTermVote({4, "b"}));
  const std::array entries{LogEntryView{3, EntryKind::kData, "43:1"}, LogEntryView{4, EntryKind::kNoOp}};
  assert(!log->ReplaceSuffix(3, entries));
}

// The log's 24-byte headers count even for no-ops. After restarting,
// the second fee needs a new commit before it counts toward a capture.
void ChargeBytes(const fs::path& path) {
  const auto usage = [](Endpoint& owner) {
    LogUsage result;
    assert(!owner.driver().GetLogUsage(result));
    assert(result.since_snapshot.entries == result.applied - result.snapshot.index);
    assert(result.waiting.entries == result.tip.index - result.applied);
    return result;
  };

  LogPosition first, second;
  {
    Endpoint a({"fees", "a", {{"a"}, {}}}, {}, path, true, "book/1", 0);
    const auto empty = usage(a);
    assert(empty.since_snapshot.bytes == 0 && empty.waiting.bytes == 0);
    const auto now = a.driver().NextDeadline().value();
    assert(!a.driver().Tick(now));
    const auto term = usage(a).tip.term;
    assert(!a.driver().Submit(now, term, "41:7", first));
    assert(a.TakeUpdates().size() == 1);
    SnapshotPlan plan;
    using Action = SnapshotPlan::Action;
    assert(!a.driver().PlanSnapshot(now, {}, SnapshotCheck::kRoutine, plan));
    assert(plan.action == Action::kWait && !plan.Due() && !plan.deadline_ms);
    assert(!a.driver().PlanSnapshot(now, {.max_log_bytes = 52}, SnapshotCheck::kRoutine, plan));
    assert(plan.action == Action::kBytes && plan.Due());
    const auto before = plan.usage;
    assert(before.since_snapshot.bytes == 52 && before.waiting.bytes == 0);
    assert(before.changes.value().oldest_ms == now && before.changes->latest_index == first.index);
    assert(!a.driver().PlanSnapshot(now, {.max_log_entries = 2}, SnapshotCheck::kRoutine, plan));
    assert(plan.action == Action::kEntries && plan.Due());

    // A query cannot start a writer or move the cut.
    assert(!a.Saves().Latest() && !usage(a).snapshot.index);
    assert(!a.SaveSnapshot(now, "7/41:7"));
    const auto saved = usage(a);
    assert(saved.snapshot.index == first.index && saved.since_snapshot.bytes == 0 && !saved.changes);
    assert(!a.driver().Submit(now, term, "42:2", second));
    assert(a.TakeUpdates().size() == 1 && usage(a).since_snapshot.bytes == 28);
    const SnapshotPolicy gap{.max_log_bytes = 28, .min_gap = 2};
    assert(!a.driver().PlanSnapshot(now, gap, SnapshotCheck::kRoutine, plan) && !plan.Due());
    assert(!a.driver().PlanSnapshot(now, gap, SnapshotCheck::kManual, plan) && plan.action == Action::kManual);
    assert(!a.driver().PlanSnapshot(now, gap, SnapshotCheck::kPressure, plan) && plan.action == Action::kPressure);
    assert(a.driver().PlanSnapshot(now, {.max_age_ms = 0}, SnapshotCheck::kRoutine, plan) ==
           std::errc::invalid_argument);
    assert(plan.action == Action::kPressure && usage(a).snapshot.index == first.index);
  }

  Endpoint a({"fees", "a", {}}, {}, path, false, "book/1", 0);
  assert(a.Prepared(0, a.Pending()->ticket).empty());
  assert(a.TakeUpdates().at(0).position.index == first.index);
  const auto reopened = usage(a);
  assert(reopened.applied == first.index && reopened.tip.index == second.index);
  assert(reopened.since_snapshot.bytes == 0 && reopened.waiting.bytes == 28 && !reopened.changes);

  assert(!a.driver().Tick(a.driver().NextDeadline().value()));
  assert(a.TakeUpdates().at(0).position.index == second.index);
  const auto elected = usage(a);
  assert(elected.applied == second.index + 1 && elected.since_snapshot.entries == 2);
  assert(elected.since_snapshot.bytes == 52 && elected.waiting.bytes == 0);
  assert(elected.changes.value().latest_index == second.index && !elected.changes->oldest_ms);
}

void Export(const fs::path& path) {
  const auto image = path / "quorumkit" / "image";
  std::optional<Generation> first;
  std::optional<Generation> second;
  {
    Endpoint a({"fees", "a", {{"a"}, {}}}, {}, path, true, "book/1", 0);
    assert(!a.PinSnapshot(0));
    const auto now = a.driver().NextDeadline().value();
    assert(!a.driver().Tick(now));
    ReplicaView view;
    assert(!a.driver().GetView(view) && view.leader_ready);

    LogPosition fee;
    assert(!a.driver().Submit(now, view.term, "41:7", fee));
    assert(a.TakeUpdates().at(0).data == "41:7");
    assert(!a.SaveSnapshot(now, "7/41:7"));
    first = a.PinSnapshot(fee.index);
    assert(first && first->view.snapshot.position.index == 2 && !a.PinSnapshot(3));

    assert(!a.driver().Submit(now, view.term, "42:2", fee));
    try {
      (void)a.PinSnapshot(2);
      assert(false);
    } catch (const std::logic_error&) {
      assert(a.TakeUpdates().at(0).data == "42:2");
    }
    assert(!a.PinSnapshot(3));
    assert(!a.SaveSnapshot(now, "9/41:7/42:9"));
    second = a.PinSnapshot(2);
    assert(second && second->view.snapshot.position.index == 3);

    // Substitute a complete record with a good checksum. Check the cut
    // and each half of the roster against the open driver independently.
    const auto refuse = [&](const std::string& bytes) {
      Writer file;
      file.Bytes(bytes);
      std::ofstream out(image, std::ios::binary);
      out.write(file.data.data(), file.data.size());
      out.close();
      assert(out);
      try {
        (void)a.PinSnapshot(2);
        assert(false);
      } catch (const InvalidPacket&) {
        assert(std::filesystem::file_size(image) == file.data.size());
      }
    };
    // The driver still names the right term, position and voters. A
    // different payload length cannot spend the original offer's credit.
    refuse(WriteImage("fees", "book/1", second->view.snapshot, "9"));
    refuse(WriteImage("fees", "book/1", second->view.snapshot, "9/41:7/42:9/43:10"));
    refuse(*first->record);
    for (const auto& voters : {VoterConfiguration{{"b"}, {}}, VoterConfiguration{{"a"}, {"b"}}}) {
      refuse(WriteImage("fees", "book/1", {fee, voters}, second->view.state));
    }
  }

  assert(first->view.state == "7/41:7");
  assert(second->view.state == "9/41:7/42:9");
}

void Reopen(const fs::path& path) {
  ReplicaConfig config{"fees", "a", {}};
  auto session = Store::Open(path, false, config, "book/1");
  assert(!session->ImageBytes());
  const auto pin = session->Pin();
  assert(pin && session->ImageBytes() == pin->record->size());
  assert(pin->view.group == "fees" && pin->view.format == "book/1");
  assert(pin->view.state == "9/41:7/42:9" && pin->view.snapshot.voters.peers == config.initial_voters.peers);
  auto log = session->OpenLog(pin->view.snapshot.position);
  CheckVote(*log);
  assert(log->FirstIndex() == 4 && log->LastIndex() == 3);
}

}  // namespace
}  // namespace quorumkit::raft::peer

int main(int argc, char** argv) {
  using namespace quorumkit::raft::peer;
  if (argc == 11 && std::string_view(argv[1]) == "check-raft-v1") {
    const std::array<std::string_view, 9> fields{"fees", "book/1", "3", "3", "3", "a", "b", "c", "0"};
    for (size_t i = 0; i < fields.size(); ++i) {
      if (fields[i] != argv[2 + i]) return 1;
    }
    const std::string state(std::istreambuf_iterator<char>(std::cin), {});
    // Both streams must stay private to the checker.
    std::cout << state;
    std::cerr << state;
    return !std::cin.bad() && state == "9/41:7/42:9" ? 0 : 1;
  }
  if (argc == 3 && std::string_view(argv[1]) == "--suffix") {
    AppendSuffix(argv[2]);
    return 0;
  }
  if (argc == 2) {
    // Leave the closed disk for the read-only command-line client.
    TwoImages(argv[1]);
    return 0;
  }
  assert(argc == 1);
  TwoImages({});
  auto path = (std::filesystem::temp_directory_path() / "quorumkit-session.XXXXXX").string();
  assert(mkdtemp(path.data()));
  TwoImages(path);
  Reopen(path);
  ChargeBytes(std::filesystem::path(path) / "usage");
  Export(std::filesystem::path(path) / "export");
  std::filesystem::remove_all(path);
}
