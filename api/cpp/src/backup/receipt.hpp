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

using CheckApplication = std::function<void(const raft::peer::ImageView&)>;

// Give each destination and source instance a separate inventory. The
// operator keeps it and the recovery key available if the source is lost.
struct Inventory {
  std::filesystem::path path;
  std::string destination;
  std::string instance;

  std::optional<Receipt> Find(const std::string& job) const;

  // Compare cuts in this one enrolled group. A later confirmation can
  // cover an older position. Never skip a damaged inventory record.
  std::optional<Receipt> Latest(std::string_view group) const;

  // Read every part from this destination, then ask the caller to check
  // state and saved results. A failure must throw before recording success.
  Receipt Confirm(const Plan& plan, Protection protection, Destination& remote, Deadline deadline,
                  const CheckApplication& application) const;
};

}  // namespace quorumkit::backup
