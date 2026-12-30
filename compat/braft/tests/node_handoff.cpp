// Can stock braft read the south office disk after the Node shim led a
// correction and saved a snapshot? Keep the other two voters online.
#include "quorumkit/braft/configuration_record.hpp"
#include "quorumkit/braft/segment_log.hpp"
#include "stock_fixture.hpp"

namespace stock_test {
namespace {

class ReopenedOffice final : public StockState {
 public:
  int on_snapshot_load(braft::SnapshotReader* reader) override {
    std::ifstream file(std::filesystem::path(reader->get_path()) / "state");
    std::vector<std::string> names;
    for (std::string name; std::getline(file, name);) {
      names.push_back(name);
      applied.Append(name);
    }

    return file.eof() && names == std::vector<std::string>{"Dave", "Steve"} ? 0 : -1;
  }
};

// Check the voter's term, vote, application entries and every voter list
// between owners. After compaction the snapshot carries the first list.
compat::HardState CheckOffice(const std::filesystem::path& root, const std::vector<braft::PeerId>& voters,
                              uint64_t term, std::optional<uint64_t> snapshot_term,
                              const std::vector<std::string>& suffix) {
  compat::HardState state;
  Check(compat::LoadHardState(root / "raft_meta", state), "read the south office vote");
  Require(std::cmp_equal(state.term, term), "wrong term at handoff");
  Require(!state.voted_for || state.voted_for == voters.front().to_string(), "vote for an unexpected candidate");

  std::vector<std::string> expected;
  for (const auto& peer : voters) {
    expected.push_back(peer.to_string());
  }

  std::optional<compat::PublishedSnapshot> image;
  Check(compat::LoadLatestSnapshot(root / "snapshot", image), "read the south office snapshot");
  Require(image.has_value() == snapshot_term.has_value(), "wrong snapshot count at handoff");
  if (image) {
    const auto& meta = image->manifest;
    Require(meta.old_peers.empty() && std::ranges::is_permutation(meta.peers, expected), "snapshot changed voters");
    Require(meta.index > 0 && std::cmp_equal(meta.term, *snapshot_term), "wrong snapshot term at handoff");
  }

  std::error_code ec;
  auto log = compat::SegmentLog::Open(root / "log", {}, ec);
  Check(ec, "open the south office log");
  Require(log && log->FirstIndex() == (image ? image->manifest.index + 1 : 1), "gap after the snapshot");

  std::vector<std::string> data;
  bool found_voters = image.has_value();
  for (auto i = log->FirstIndex(); i <= log->LastIndex(); ++i) {
    compat::StoredLogRecord record;
    Check(log->Read(i, record), "read a south office entry");
    if (record.type == compat::EntryType::kConfiguration) {
      quorumkit::raft::VoterConfiguration config;
      Check(compat::DecodeConfiguration(record.payload, config), "decode voter list");
      Require(config.old_peers.empty() && std::ranges::is_permutation(config.peers, expected), "log changed voters");
      found_voters = true;
    } else if (record.type == compat::EntryType::kData) {
      data.push_back(record.payload);
    }
  }

  Require(found_voters && data == suffix && log->Term(log->LastIndex()) == state.term, "wrong log at handoff");
  return state;
}

}  // namespace

void NodeHandoff(const char* shim) {
  TempDirectory front, archive, office;
  StockServer north, east;
  auto south = std::make_unique<StockServer>();
  const auto local = south->Peer();
  const std::vector voters{north.Peer(), east.Peer(), local};
  StockState front_state, archive_state;
  StockNode leader(north.Peer(), front.Path(), voters, front_state, 1800, true);

  // Leave the archive down for the first election. The south office
  // has to save its vote for the front desk to win.
  uint64_t first;
  std::unique_ptr<StockNode> follower;
  {
    StockState original;
    StockNode node(local, office.Path(), voters, original, 6000);
    first = front_state.applied.WaitForLeader();
    leader.Submit(first, "Dave");
    original.applied.WaitForData({"Dave"});

    // Restore a second live voter before taking the south office down.
    follower = std::make_unique<StockNode>(east.Peer(), archive.Path(), voters, archive_state, 6000);
    archive_state.applied.WaitForData({"Dave"});
  }

  south.reset();
  const auto original = CheckOffice(office.Path(), voters, first, std::nullopt, {"Dave"});
  Require(original.voted_for == north.Peer().to_string(), "lost initial vote");

  auto replacement = std::async(std::launch::async, [&] {
    RunChild(shim, {"lead-from-disk", office.Path().string(), local.to_string(), north.Peer().to_string()});
  });

  // The shim asks for leadership after replay. It writes Steve, saves a
  // snapshot and writes checked before transferring back to the front desk.
  const auto returned = front_state.applied.WaitForLeader(first);
  Require(returned == first + 2, "expected one term for each leadership transfer");
  leader.Submit(returned, "filed");
  std::vector<std::string> expected{"Dave", "Steve", "checked", "filed"};
  front_state.applied.WaitForData(expected);
  archive_state.applied.WaitForData(expected);
  replacement.get();

  const auto saved = CheckOffice(office.Path(), voters, returned, first + 1, {"checked", "filed"});

  // No bootstrap voters or application state. Stock must recover both
  // from the latest disk and accept another command from the same leader.
  StockServer rollback(local.addr);
  {
    ReopenedOffice recovered;
    StockNode node(local, office.Path(), {}, recovered, 6000);
    recovered.applied.WaitForData(expected);
    expected.push_back("confirmed");
    leader.Submit(returned, expected.back());
    recovered.applied.WaitForData(expected);
    front_state.applied.WaitForData(expected);
    archive_state.applied.WaitForData(expected);
  }

  const auto reopened = CheckOffice(office.Path(), voters, returned, first + 1, {"checked", "filed", "confirmed"});
  Require(reopened.voted_for == saved.voted_for, "reopening the snapshot changed the vote");
}

}  // namespace stock_test
