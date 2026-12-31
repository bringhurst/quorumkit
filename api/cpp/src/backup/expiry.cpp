// Which jobs can the operator review for removal? Keep the greatest
// cut in each requested UTC calendar window. A late upload of an older
// book cannot displace the latest verified position.
#include "expiry.hpp"

#include <map>

#include "digest.hpp"
#include "record.hpp"

namespace quorumkit::backup {
namespace {

constexpr uint64_t kHourMs = 60 * 60 * 1000;

struct Windows {
  uint64_t current;
  uint32_t count;
  std::set<uint64_t> chosen{};

  // Visit each distinct cut in descending order. The first occurrence
  // of an eligible hour, day or week wins that window.
  bool First(uint64_t slot) { return slot <= current && current - slot < count && chosen.insert(slot).second; }
};

// Day zero was Thursday. The first Monday boundary falls on day four.
uint64_t Week(uint64_t day) { return (day + 3) / 7; }

void Protect(const std::set<std::string>& jobs, const std::map<std::string, Selection*>& known, Keep reason) {
  for (const auto& job : jobs) {
    const auto found = known.find(job);
    if (found == known.end()) throw std::invalid_argument("Missing protected recovery point");
    found->second->reasons.insert(reason);
  }
}

Digest Review(const Inventory& inventory, std::string_view group, const Retention& policy,
              const std::vector<Selection>& entries) {
  bytes::Writer header;
  header.data = "QKXP\x01";
  header.Bytes(inventory.instance);
  header.Bytes(inventory.destination);
  header.Bytes(group);
  header.Long(policy.as_of_ms);
  header.Long(policy.hours);
  header.Long(policy.days);
  header.Long(policy.weeks);
  header.Count(entries.size());

  // A new receipt, a changed hold or a different restore set invalidates
  // this review even when it chooses the same candidate for deletion.
  detail::DigestStream hash;
  hash.Add(header.data);
  for (const auto& entry : entries) {
    bytes::Writer row;
    row.Bytes(detail::EncodeReceipt(entry.receipt));
    row.Count(entry.reasons.size());
    for (const auto reason : entry.reasons) row.Byte(static_cast<uint8_t>(reason));
    hash.Add(row.data);
  }
  return hash.Finish();
}

}  // namespace

Preview PreviewExpiry(const Inventory& inventory, std::string_view group, const Retention& policy) {
  return detail::Select(inventory, group, policy, inventory.List(group));
}

Preview detail::Select(const Inventory& inventory, std::string_view group, const Retention& policy,
                       std::vector<Receipt> receipts) {
  const auto hour = policy.as_of_ms / kHourMs;
  Windows hours{hour, policy.hours};
  Windows days{hour / 24, policy.days};
  Windows weeks{Week(hour / 24), policy.weeks};

  std::vector<Selection> entries;
  // Keep pointers valid until both protection lists have been checked.
  entries.reserve(receipts.size());
  std::map<std::string, Selection*> known;
  std::optional<uint64_t> previous;
  for (auto& receipt : receipts) {
    auto& entry = entries.emplace_back(Selection{std::move(receipt), {}});
    const auto& plan = entry.receipt.plan;
    if (plan.captured_ms > policy.as_of_ms || entry.receipt.confirmed_ms > policy.as_of_ms) {
      throw std::invalid_argument("Review predates a recovery point");
    }
    if (!known.emplace(plan.source.job, &entry).second) throw std::runtime_error("Repeated backup job");

    // Inventory::Latest uses the same tie break. Repeated uploads of a
    // single position cannot fill multiple windows.
    if (!previous) entry.reasons.insert(Keep::kLatest);
    if (previous == plan.Through()) continue;
    previous = plan.Through();
    const auto captured = plan.captured_ms / kHourMs;
    if (hours.First(captured)) entry.reasons.insert(Keep::kHour);
    if (days.First(captured / 24)) entry.reasons.insert(Keep::kDay);
    if (weeks.First(Week(captured / 24))) entry.reasons.insert(Keep::kWeek);
  }
  Protect(policy.holds, known, Keep::kHold);
  Protect(policy.restoring, known, Keep::kRestore);
  const auto digest = Review(inventory, group, policy, entries);
  return {std::move(entries), digest};
}

}  // namespace quorumkit::backup
