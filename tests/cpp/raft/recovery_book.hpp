// Recovery drill: the old joint group saved both fees at (8, 21).
// The source record and the archive stay outside the new voter store.
#pragma once

#include <cassert>
#include <filesystem>
#include <stdexcept>

#include "record.hpp"
#include "recovery.hpp"

namespace drill {

namespace fs = std::filesystem;
namespace backup = quorumkit::backup;
namespace recovery = backup::recovery;
namespace raft = quorumkit::raft;

inline constexpr backup::Budget kBudget{256 << 20, 1 << 20};
inline constexpr std::array<unsigned char, 32> kExample{1, 2, 3};
inline const backup::Protection kKey{"fixture", kExample};
inline const std::string kBook{2, 41, 7, 7, 42, 2, 9};

inline backup::Deadline Wait() { return {backup::Deadline::Clock::now() + std::chrono::seconds(30)}; }

inline fs::path Private(const fs::path& directory) {
  assert(fs::create_directories(directory));
  fs::permissions(directory, fs::perms::owner_all);
  return directory;
}

template <class Failure, class Action>
void Reject(Action action) {
  try {
    action();
    assert(false);
  } catch (const Failure&) {
  }
}

inline void CheckSource(const raft::peer::ImageView& view) {
  assert(view.group == "fees" && view.format == "receipts/1");
  assert(view.snapshot.position.term == 8 && view.snapshot.position.index == 21);
  assert((view.snapshot.voters.peers == std::vector<std::string>{"x", "y", "z"}));
  assert((view.snapshot.voters.old_peers == std::vector<std::string>{"x", "y"}));
  assert(view.state == kBook);
}

inline recovery::Approval Decision(const fs::path& root) {
  const backup::Inventory inventory{root / "receipts", "west", "district-2026"};
  const auto receipt = inventory.Find("morning");
  assert(receipt && receipt->plan.Through() == 21);
  return {*receipt,      "district-2027",         "fees-east",       {"a", "b", "c"}, "alice", 5,
          "approval-37", "old-writers-fenced-12", "unknown-after-21"};
}

inline recovery::Approval Approve(const fs::path& root) {
  const auto spool = Private(root / "queue");
  auto site = backup::Directory(Private(root / "site"));
  const backup::Source source{"district-2026", "morning", "fees", "receipts/1", 21};
  const backup::Inventory inventory{Private(root / "receipts"), "west", source.instance};
  const raft::SnapshotMetadata old{{8, 21}, {{"x", "y", "z"}, {"x", "y"}}};
  const auto bytes = raft::peer::WriteImage(source.group, source.format, old, kBook);
  Private(spool / source.job);
  const backup::Plan request{source, "fixture", 1000, old.position, bytes.size(), {}};
  const auto plan = backup::detail::PrepareRecord(spool, request, bytes, kBudget, kKey, Wait());
  backup::Upload(spool, plan, kKey, {"west", *site, kBudget}, Wait());
  inventory.Confirm(plan, kKey, *site, Wait(), CheckSource);
  fs::remove_all(spool);

  return Decision(root);
}

}  // namespace drill
