// Does the next membership read name the final entry of the change?
// Let the launcher compare the two after every change (Raft §6).
#include <cassert>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <string>
#include <string_view>
#include <utility>

#include "quorumkit/raft/capture.hpp"
#include "quorumkit/raft/peer.hpp"

namespace {

using namespace std::chrono_literals;
using quorumkit::raft::MembershipView;
using quorumkit::raft::Peer;

constexpr size_t kImageSize = 64 * 1024 * 1024;

// No encoder runs at the reserve. The second reading covers a full
// stage, both rosters and 8 MiB of growth during the save.
void Capture(Peer& peer, const std::string& edits, uint64_t term, bool transfer) {
  using Pool = quorumkit::raft::SnapshotPool;
  peer.PaceSnapshotTransfers({8 << 20, 68 << 20});
  peer.ShareSnapshotTransfers(quorumkit::raft::TransferPool({1, 476 << 20, 6, 500, false}));

  const uint64_t index = transfer ? 2 : 20;
  const Pool pool({1, 512 << 20, 68 << 20, 16 << 20});
  Pool::Request request{{.max_log_entries = index},
                        quorumkit::raft::SnapshotCheck::kRoutine,
                        kImageSize,
                        128 << 20,
                        8 << 20,
                        4096,
                        Peer::Now() + 9000,
                        16 << 20,
                        index};
  const auto skipped = [&] { return std::get<Pool::Skipped>(pool.Reserve(peer, request)); };
  assert(skipped().reason == Pool::Reason::kReserve);

  request.free_bytes = 128 << 20;
  {
    auto job = std::get<Pool::Ticket>(pool.Reserve(peer, request));
    assert(job.Index() == index && job.Trigger() == quorumkit::raft::SnapshotPlan::Action::kEntries);
    auto image = edits;
    if (transfer) image.resize(kImageSize);
    const auto cut = job.Publish(peer, image).value();
    assert(cut.term == term && cut.index == index);
  }
  const auto covered = skipped();
  assert(covered.reason == Pool::Reason::kUnchanged && covered.base == index);
}

void CheckImage(Peer& peer, uint64_t term, bool transfer, bool restored) {
  const uint64_t cut = transfer ? 2 : 20;
  const uint64_t gus = transfer ? 6 : 21;
  const auto view = peer.GetDiagnostics();
  const auto& log = view.log.value();
  assert(!view.stopped && !view.needs_drain && view.image_step == Peer::ImageStep::kIdle);
  assert(log.snapshot.value().term == term && log.snapshot->index == cut && log.first_index == cut + 1);
  assert(log.tip.value().index >= log.committed && log.committed >= log.applied && log.applied >= gus);
  assert(view.last_restore.has_value() == restored);
  assert(!restored || (view.last_restore->term == term && view.last_restore->index == cut));
  assert(view.last_update.value().term == term && view.last_update->index == gus);

  const uint64_t bytes = transfer ? 121 : 27;
  const auto plan = peer.PlanSnapshot({.max_log_bytes = bytes}, quorumkit::raft::SnapshotCheck::kRoutine);
  assert(plan.action == quorumkit::raft::SnapshotPlan::Action::kBytes && plan.Due());
  assert(plan.usage.applied >= gus && plan.usage.changes.value().latest_index == gus);
  assert(plan.usage.since_snapshot.entries == plan.usage.applied - cut);
  assert(plan.usage.since_snapshot.bytes == bytes + 24 * (plan.usage.applied - gus));

  const auto seen = peer.GetInstallations();
  assert(seen.reopened + seen.activated == restored);
  assert(seen.validated == seen.published && seen.published == seen.ready && seen.ready == seen.activated);
  if (seen.activated) {
    assert(seen.edits.cut.index == cut && seen.edits.cut.term == term && seen.edits.first_index == 1);
    assert(seen.publication == Peer::Publication::kPublished);
    assert(seen.edits.through == quorumkit::raft::InstallProgress::Step::kLoadReturned);
    assert(seen.offers == 1 + seen.covered && seen.image_bytes == seen.offers * (kImageSize + 66));
  }

  const auto sent = peer.GetSnapshotTransfers();
  assert(!sent.saturated && !sent.outstanding && sent.replies + sent.no_reply == sent.encoded);
  if (transfer && !restored) {
    assert(sent.encoded == sent.retries + 1 && sent.replies && sent.latest.value().term == term &&
           sent.latest->index == cut);
    assert(sent.peak_request_bytes == kImageSize + 97);
    assert(sent.request_bytes == sent.encoded * (kImageSize + 97));
    assert(sent.retry_bytes == sent.retries * (kImageSize + 97));
  } else {
    assert(!sent.encoded && !sent.latest);
  }

  const auto batch = peer.TakeSnapshotSaves();
  assert(!batch.dropped && batch.records.size() == (restored ? 0u : 1u));
  assert(peer.LatestSnapshotSave().has_value() == !restored);
  if (!restored) {
    const auto& saved = batch.records.at(0);
    assert(saved.result == Peer::SaveResult::kComplete && saved.cut.value().term == term && saved.cut->index == cut);
    assert(saved.trigger == quorumkit::raft::SnapshotPlan::Action::kEntries);
    assert(saved.state_bytes == (transfer ? kImageSize : 12));
    assert(saved.image_bytes == (transfer ? kImageSize + 66 : 77));
  }
}

Peer Open(Peer::Options options, bool reopen) {
  if (reopen) {
    return Peer::Reopen(std::move(options));
  }
  if (options.local == "a") {
    return Peer::Create(std::move(options), {"a"});
  }

  return Peer::JoinAsLearner(std::move(options));
}

MembershipView Membership(Peer& peer, uint64_t term) {
  const auto read = peer.ReadMembership(term);
  auto view = peer.CheckMembership(read);
  while (!view) {
    peer.Step();
    view = peer.CheckMembership(read);
  }

  assert(!view->target && view->voters.old_peers.empty());
  std::cout << view->group << ' ' << view->term << ' ' << view->configuration_index << ' ' << view->applied << ' ';
  for (const auto& voter : view->voters.peers) {
    std::cout << voter;
  }
  std::cout << std::endl;
  return *view;
}

enum class Edit { kAdd, kRemove };

void Change(Peer& peer, uint64_t term, Edit edit, std::string_view names) {
  for (const char name : names) {
    const auto approved = Membership(peer, term);
    const std::string voter(1, name);
    const auto change = edit == Edit::kAdd ? peer.AddVoter(voter, approved) : peer.RemoveVoter(voter, approved);

    auto reply = peer.CheckChange(change);
    while (!reply) {
      peer.Step();
      reply = peer.CheckChange(change);
    }

    std::cout << reply->group << ' ' << reply->position.term << ' ' << reply->position.index << std::endl;

    // E needs approval from the list that includes D.
    if (edit == Edit::kAdd && name == 'd') {
      try {
        (void)peer.AddVoter("e", approved);
        assert(false);
      } catch (const Peer::StaleMembership&) {
        std::cout << "stale abc" << std::endl;
      }
    }
  }
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc >= 6);
  const std::string_view phase(argv[1]);
  const bool transfer = phase == "transfer" || phase == "replay";
  const bool restore = phase == "restore" || phase == "replay";
  const bool reopen = phase == "reopen" || phase == "snapshot" || restore;
  assert(argc == (restore ? 9 : reopen ? 10 : 6));
  const bool leader = std::string_view(argv[2]) == "a";

  std::string edits;
  int count = 0;
  Peer::Options options{"registry", argv[2], argv[3], [&](quorumkit::raft::AppliedData entry) {
                          edits += entry.data;
                          ++count;
                        }};
  options.snapshot_format = transfer ? "padded/1" : "names/1";
  options.prepare_restore = [&](quorumkit::raft::AppliedData image) {
    assert(edits.empty());
    if (transfer) {
      assert(image.position.index == 2 && image.data.size() == kImageSize);
      assert(image.data.starts_with("Steve") && image.data.find_first_not_of('\0', 5) == std::string::npos);
      image.data.resize(5);
    } else {
      assert(image.position.index == 20 && image.data == "SteveShirley");
    }
    return [&, saved = std::move(image.data)]() mutable {
      edits = std::move(saved);
      ++count;
    };
  };

  auto peer = Open(std::move(options), reopen);
  const quorumkit::raft::TransferPool stages({1, 476 << 20, 6, 500, false});
  if (!leader && !reopen) peer.ShareSnapshotInstalls(stages);

  peer.Connect(argv[4], transfer ? 9000ms : 500ms);

  if (reopen) {
    const Peer::CommitPosition last{argv[6], {std::stoull(argv[7]), std::stoull(argv[8])}};
    while (!peer.HasApplied(last)) {
      peer.Step();
    }

    if (restore) {
      assert(peer.GetInstallations().reopened == 1);
      CheckImage(peer, last.position.term, transfer, true);
    }
    std::cout << edits << std::endl;
    if (restore) {
      // Either voter can win the election. Keep the first one to
      // apply Gus serving until the other learns the same commit.
      while (transfer && std::filesystem::exists(argv[5])) {
        peer.Step(50ms);
      }
      return 0;
    }
  }

  uint64_t term = 0;
  if (leader) {
    while (!peer.GetStatus().leader_ready) {
      peer.Step();
    }

    term = peer.GetStatus().term;
    if (transfer) {
      (void)peer.Propose(term, "Steve");
      assert(edits == "Steve");
      Capture(peer, edits, term, true);
      (void)peer.Propose(term, "Shirley");
      Change(peer, term, Edit::kAdd, "b");
      Membership(peer, term);
      (void)peer.Propose(term, "Gus");
    } else if (reopen) {
      Peer::Retire("b", argv[9], Membership(peer, term));

      if (phase == "snapshot") {
        Capture(peer, edits, term, false);
      }

      (void)peer.Propose(term, "Gus");
    } else {
      (void)peer.Propose(term, "Steve");
      Change(peer, term, Edit::kAdd, "bcde");
      (void)peer.Propose(term, "Shirley");
    }
  }

  while (count < (reopen || transfer ? 3 : 2)) {
    peer.Step();
  }

  if (transfer || phase == "snapshot") {
    assert(!peer.GetInstallations().reopened);
    CheckImage(peer, transfer ? 2 : term, transfer, !leader);
  }

  if (!leader && !reopen) {
    const auto usage = stages.Read().value();
    assert(!usage.jobs && !usage.bytes && !usage.waiting);
    const auto bytes = kImageSize + 66 + 6 * (kImageSize + 97);
    assert(usage.peak_jobs == (transfer ? 1u : 0u) && usage.peak_bytes == (transfer ? bytes : 0));
  }
  std::cout << edits << std::endl;
  if (reopen) {
    return 0;
  }

  while (std::filesystem::exists(leader && !transfer ? argv[1] : argv[5])) {
    peer.Step(50ms);
  }

  if (leader && !transfer) {
    Change(peer, term, Edit::kRemove, "edcb");
    Membership(peer, term);
  }
}
