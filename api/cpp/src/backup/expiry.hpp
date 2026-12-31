// A was idle for a day. Do 24 hourly checks give Bob 24 recovery
// points? Count one position once and protect the newest at each site.
#pragma once

#include <set>

#include "receipt.hpp"

namespace quorumkit::backup {

struct Retention {
  uint64_t as_of_ms;  // UTC milliseconds since the Unix epoch.
  uint32_t hours = 24;
  uint32_t days = 14;
  uint32_t weeks = 8;
  std::set<std::string> holds{};
  std::set<std::string> restoring{};
};

enum class Keep : uint8_t { kLatest, kHold, kRestore, kHour, kDay, kWeek };

struct Selection {
  Receipt receipt;
  std::set<Keep> reasons;

  bool Candidate() const { return reasons.empty(); }
};

struct Preview {
  // Ordered by decreasing protocol position. The review covers the full
  // inventory and the protection rules, including any holds on old jobs.
  std::vector<Selection> entries;
  Digest review;
};

// Read the operator inventory for one destination. No destination
// credentials or deletion rights are needed for a preview.
Preview PreviewExpiry(const Inventory& inventory, std::string_view group, const Retention& policy);

namespace detail {
Preview Select(const Inventory& inventory, std::string_view group, const Retention& policy,
               std::vector<Receipt> receipts);
}  // namespace detail

}  // namespace quorumkit::backup
