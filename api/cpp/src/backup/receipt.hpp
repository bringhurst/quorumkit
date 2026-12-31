// A verified copy needs a durable address outside the failed site. Keep
// one receipt per job in an independent, trusted operator directory.
#pragma once

#include "archive.hpp"

namespace quorumkit::backup {

struct Receipt {
  Plan plan;
  std::string destination;
  uint64_t confirmed_ms;  // UTC milliseconds since the Unix epoch after read-back.
};

namespace detail {
// The recovery decision includes the exact record from the inventory.
std::string EncodeReceipt(const Receipt& receipt);
Receipt DecodeReceipt(std::string_view bytes);
bool Newer(const Receipt& left, const Receipt& right);
}  // namespace detail

using CheckApplication = std::function<void(const raft::peer::ImageView&)>;

struct RaftGroup {};
struct BraftGroup {};
struct PaxosGroup {
  Digest policy;
};

// Give each destination and source instance a separate inventory. The
// operator keeps it and the recovery key available if the source is lost.
struct Inventory {
  std::filesystem::path path;
  std::string destination;
  std::string instance;
  std::variant<RaftGroup, PaxosGroup, BraftGroup> enrollment = RaftGroup{};

  bool Matches(const Plan& plan) const;
  std::optional<Receipt> Find(const std::string& job) const;

  // Compare cuts in this one enrolled group. A later confirmation can
  // cover an older position. Never skip a damaged inventory record.
  std::optional<Receipt> Latest(std::string_view group) const;

  // Read one consistent inventory in decreasing coverage order. Refuse
  // an oversized review before collecting more than 16,384 receipts.
  std::vector<Receipt> List(std::string_view group) const;

  // Read every part from this destination, then ask the caller to check
  // state and saved results. A failure must throw before recording success.
  Receipt Confirm(const Plan& plan, Protection protection, Destination& remote, Deadline deadline,
                  const CheckApplication& application) const;

 private:
  friend class CheckpointArchive;
  friend class FileArchive;
  friend class Removal;
  std::vector<Receipt> LockedList(std::string_view group, const storage::File& lease) const;
  Receipt Record(const Plan& plan) const;
};

}  // namespace quorumkit::backup
