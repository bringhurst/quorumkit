// Monday 00:30 UTC. Sunday ended a day and a week half an hour ago.
// Which copy of the fee book survives the hourly, daily and weekly cuts?
#include "expiry.hpp"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <map>

#include "proto_file.hpp"

namespace {

using namespace quorumkit::backup;
namespace fs = std::filesystem;
constexpr uint64_t kHour = 3600000;
constexpr uint64_t kDay = 24 * kHour;
constexpr uint64_t kNow = 67 * kDay + kHour / 2;

template <class Action>
void Reject(Action action) {
  try {
    action();
    assert(false);
  } catch (const std::exception&) {
  }
}

void Saved(const Inventory& site, const std::string& job, uint64_t cut, uint64_t time) {
  const Source source{site.instance, job, "fees", "receipts/1", cut};
  const Plan plan{source, "example", time, quorumkit::raft::LogPosition{2, cut}, 100, Hash(job)};
  const Receipt receipt{plan, site.destination, kNow};
  const auto record = detail::EncodeReceipt(receipt);
  const auto file = "receipt-" + job;
  assert(!quorumkit::braft::detail::WriteProtoFile(site.path, file.c_str(), record).error);
}

void Check(const Inventory& site) {
  Saved(site, "sunday", 9, 67 * kDay - 1);
  Saved(site, "older", 8, 67 * kDay - 2);
  Saved(site, "last-hour", 7, 66 * kDay + kHour);
  Saved(site, "too-early", 6, 66 * kDay + kHour - 1);
  Saved(site, "last-day", 5, 54 * kDay);
  Saved(site, "previous-day", 4, 54 * kDay - 1);
  Saved(site, "last-week", 3, 18 * kDay);
  Saved(site, "previous-week", 2, 18 * kDay - 1);
  Saved(site, "first", 1, 0);
  Saved(site, "retry", 10, kNow - kHour * 3);
  Saved(site, "monday", 10, 67 * kDay);

  Retention policy{kNow};
  policy.holds.insert("first");
  policy.restoring.insert("first");
  const auto selected = PreviewExpiry(site, "fees", policy);
  assert(selected.entries.size() == 11);
  assert(site.Latest("fees")->plan.source.job == "monday");
  assert(selected.entries.front().receipt.plan.source.job == "monday");
  std::map<std::string, std::set<Keep>> kept;
  for (const auto& item : selected.entries) kept.emplace(item.receipt.plan.source.job, item.reasons);
  assert((kept.at("monday") == std::set{Keep::kLatest, Keep::kHour, Keep::kDay, Keep::kWeek}));
  assert((kept.at("sunday") == std::set{Keep::kHour, Keep::kDay, Keep::kWeek}));
  assert((kept.at("last-hour") == std::set{Keep::kHour}));
  assert((kept.at("last-day") == std::set{Keep::kDay, Keep::kWeek}));
  assert((kept.at("last-week") == std::set{Keep::kWeek}));
  assert((kept.at("first") == std::set{Keep::kHold, Keep::kRestore}));
  for (const auto* job : {"retry", "older", "too-early", "previous-day", "previous-week"}) {
    assert(kept.at(job).empty());
  }

  // The job with the same cut cannot win a second hour. The largest
  // position still survives a policy with all three windows off.
  const auto only = PreviewExpiry(site, "fees", {kNow, 0, 0, 0});
  assert(only.entries.front().reasons == std::set{Keep::kLatest});
  for (size_t i = 1; i < only.entries.size(); ++i) assert(only.entries[i].Candidate());
  assert(selected.review == PreviewExpiry(site, "fees", policy).review);
  policy.holds.clear();
  assert(selected.review != PreviewExpiry(site, "fees", policy).review);
  policy.holds.insert("missing");
  Reject([&] { (void)PreviewExpiry(site, "fees", policy); });
  Reject([&] { (void)PreviewExpiry(site, "fees", {kNow - 1}); });
  Reject([&] { (void)PreviewExpiry(site, "other", {kNow}); });

  // Never silently drop a damaged job from a plan or fall back to 9.
  fs::resize_file(site.path / "receipt-monday", 10);
  Reject([&] { (void)PreviewExpiry(site, "fees", {kNow}); });
  Reject([&] { (void)site.Latest("fees"); });
}

}  // namespace

int main() {
  auto name = (fs::temp_directory_path() / "archive-expiry.XXXXXX").string();
  assert(mkdtemp(name.data()));
  Check({name, "west", "district-2026"});
  fs::remove_all(name);
}
