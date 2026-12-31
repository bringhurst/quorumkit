// Can Bob read the correction from a computer that missed the write?
#include <algorithm>
#include <array>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "quorumkit/history.hpp"
#include "record.hpp"

namespace {
using Log = std::vector<std::string>;
using namespace quorumkit::history;

struct Replica {
  Log saved;
  Log memory;
  bool online = true;
  bool eligible = true;
};

// Use three disks and apply metadata changes in order. The history
// checker sees only the two readings taken on either side of the crash.
class Group {
 public:
  enum Office { North, South, Archive };

  explicit Group(size_t minimum) : minimum_(minimum) {}

  bool Append(std::string record) {
    if (!Ready()) {
      return false;
    }

    copies_[leader_].memory.push_back(std::move(record));
    return true;
  }

  void Fetch(Office office) {
    auto& target = copies_[office];
    const auto& source = copies_[leader_].memory;
    if (!target.online || !copies_[leader_].online || office == leader_ || target.saved.size() > source.size() ||
        !std::equal(target.saved.begin(), target.saved.end(), source.begin())) {
      throw std::logic_error("Cannot extend this copy");
    }

    target.memory = source;
  }

  void Sync(Office office) {
    auto& copy = copies_[office];
    if (!copy.online) {
      throw std::logic_error("Disk offline");
    }

    copy.saved = copy.memory;
  }

  // Count only disks that can reply with the leader's whole saved log.
  // The caller can lose the reply after this count reaches the minimum.
  void Commit() {
    const auto& records = copies_[leader_].saved;
    if (!Ready() || records.size() <= high_) {
      throw std::logic_error("Cannot advance the high watermark");
    }

    for (const auto& copy : copies_) {
      if (copy.eligible && (!copy.online || copy.saved != records)) {
        throw std::logic_error("Still waiting for a sync");
      }
    }

    high_ = records.size();
  }

  void Crash(Office office) {
    auto& disk = copies_[office];
    disk.online = false;
    disk.memory = disk.saved;
  }

  void Restart(Office office) { copies_[office].online = true; }

  void Truncate(Office office, size_t cut) {
    auto& disk = copies_[office];
    if (!disk.online || disk.eligible || cut > disk.saved.size()) {
      throw std::logic_error("Cannot truncate this copy");
    }

    disk.saved.resize(cut);
    disk.memory = disk.saved;
  }

  // An assigned disk can fetch while outside the in-sync set. Compare
  // its durable bytes with the current leader's before making it eligible.
  bool Rejoin(Office office) {
    auto& disk = copies_[office];
    const auto committed = Read();
    if (!disk.online || disk.eligible || disk.saved.size() < committed.size() ||
        !std::equal(committed.begin(), committed.end(), disk.saved.begin())) {
      return false;
    }

    disk.eligible = true;
    return true;
  }

  const Log& Saved(Office office) const { return copies_[office].saved; }

  // Each election in this example removes the outgoing leader. The
  // failing variant allows a stale candidate to take over at the old count.
  void Elect(Office next, bool allowStale = false) {
    auto& candidate = copies_[next];
    if (!candidate.online || (!allowStale && !candidate.eligible)) {
      throw std::logic_error("Ineligible candidate");
    }

    copies_[leader_].eligible = false;
    candidate.eligible = true;
    leader_ = next;
  }

  Log Read() const {
    const auto& copy = copies_[leader_];
    if (!copy.online || copy.saved.size() < high_) {
      throw std::logic_error("Missing committed records");
    }

    return {copy.saved.begin(), copy.saved.begin() + high_};
  }

 private:
  bool Ready() const {
    const size_t count = std::count_if(copies_.begin(), copies_.end(), [](const auto& r) { return r.eligible; });
    return copies_[leader_].online && count >= minimum_;
  }

  std::array<Replica, 3> copies_;
  Office leader_ = Archive;
  size_t minimum_;
  size_t high_ = 0;
};

void Repair(Group& group) {
  // Gus can travel with Steve. Only Steve has committed. The archive
  // starts with the right count and the wrong second name.
  if (!group.Append("Gus") || group.Rejoin(Group::Archive)) {
    throw std::logic_error("Accepted the divergent log");
  }

  group.Truncate(Group::Archive, 1);
  group.Fetch(Group::Archive);
  if (group.Rejoin(Group::Archive)) {
    throw std::logic_error("Counted an unsynced fetch");
  }

  group.Crash(Group::Archive);
  group.Restart(Group::Archive);
  if (group.Saved(Group::Archive) != Log{"Dave"}) {
    throw std::logic_error("Lost the cut at restart");
  }

  group.Truncate(Group::Archive, 1);
  group.Fetch(Group::Archive);
  group.Sync(Group::Archive);
  if (group.Saved(Group::Archive) != Log{"Dave", "Steve", "Gus"} || !group.Rejoin(Group::Archive)) {
    throw std::logic_error("Cannot restore the archive");
  }
}

void Compare(const Reading& first, const Reading& second) {
  registry::Record(first);
  registry::Record(second);

  // Leave stdout for the saved recording. Show the SDK verdict on stderr.
  const auto verdict = CheckLog(first, second);
  if (const auto* conflict = std::get_if<Conflict>(&verdict)) {
    std::cerr << "Offset " << conflict->offset << ": " << conflict->left << " or " << conflict->right << "?\n";
  } else if (const auto* gap = std::get_if<MissingPrefix>(&verdict)) {
    std::cerr << "Reader " << gap->reader << " needs offsets [0," << gap->length << ")\n";
  } else {
    std::cerr << "Matching records: " << std::get<Agreement>(verdict).length << '\n';
  }
}
}  // namespace

int main(int argc, char** argv) {
  const std::string_view mode = argc == 2 ? argv[1] : "";
  if (mode != "all" && mode != "in-sync" && mode != "stale" && mode != "short" && mode != "missing" &&
      mode != "restored" && mode != "repair") {
    std::cerr << "Usage: election all|in-sync|stale|short|missing|restored|repair\n";
    return 1;
  }

  Group group(mode == "all" ? 3 : 2);
  group.Append("Dave");
  group.Sync(Group::Archive);
  for (auto office : {Group::North, Group::South}) {
    group.Fetch(office);
    group.Sync(office);
  }
  group.Commit();
  const auto early = group.Read();

  // The archive saves a name from file 1043. No other disk gets it.
  group.Append("Shirley");
  group.Sync(Group::Archive);
  group.Elect(Group::North);

  if (group.Append("Steve")) {
    group.Sync(Group::North);
    group.Fetch(Group::South);
    group.Sync(Group::South);
    group.Commit();
  }

  // Lose the reply to Alice. Bob asks the new leader for the same log.
  const auto before = group.Read();
  if (mode == "repair") {
    Repair(group);
  }

  group.Crash(Group::North);
  if (mode == "stale" || mode == "repair") {
    group.Elect(Group::Archive, mode == "stale");
  } else {
    group.Elect(Group::South);
  }

  const auto after = group.Read();
  const Reading first{7, 10, before};
  if (mode == "short") {
    Compare(first, {7, 20, early});
  } else if (mode == "missing" || mode == "restored") {
    const auto records = std::span(after);
    Compare(first, {7, 20, records.subspan(1), 1, records.first(mode == "restored" ? 1 : 0)});
  } else {
    Compare(first, {7, 20, after});
  }
}
