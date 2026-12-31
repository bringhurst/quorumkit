// Can Alice delete Sunday's book while Bob is restoring it? Keep the
// destination open on Bob's behalf. Interrupt each subsequent deletion
// step and retry the same reviewed keys with the last copy untouched.
#include "removal.hpp"

#include <cstdlib>

#include "recovery_book.hpp"

namespace {

using namespace drill;
using namespace backup;
using Phase = Removal::Phase;

Receipt Publish(const fs::path& spool, const Inventory& inventory, const fs::path& site, const std::string& job,
                uint64_t index, std::string_view state) {
  const Source source{inventory.instance, job, "fees", "receipts/1", index};
  Private(spool / job);
  const raft::SnapshotMetadata snapshot{{3, index}, {{"a"}, {}}};
  const auto record = raft::peer::WriteImage(source.group, source.format, snapshot, state);
  const Plan request{source, "fixture", 1000, snapshot.position, record.size(), {}};
  const auto plan = detail::PrepareRecord(spool, request, record, kBudget, kKey, Wait());
  auto remote = Directory(site);
  Upload(spool, plan, kKey, {inventory.destination, *remote, kBudget}, Wait());
  return inventory.Confirm(plan, kKey, *remote, Wait(), [&](const auto& image) { assert(image.state == state); });
}

void Run(const fs::path& root) {
  const auto site = Private(root / "west");
  const auto spool = Private(root / "queue");
  const Inventory inventory{Private(root / "receipts"), "west", "district-2026"};
  const std::string seven(8 << 20, '7');
  const auto earlier = Publish(spool, inventory, site, "sunday", 20, seven);
  const auto latest = Publish(spool, inventory, site, "monday", 21, kBook);
  const Retention policy{latest.confirmed_ms, 0, 0, 0};
  const auto preview = PreviewExpiry(inventory, "fees", policy);
  assert(preview.entries.size() == 2 && preview.entries.back().Candidate());
  const Consent remove{preview.review, earlier, "review-12"};
  const auto path = site / "v1/district-2026/sunday";
  const auto last = site / "v1/district-2026/monday/parts/0";

  // The latest receipt stays protected even with all time windows off.
  Reject<std::runtime_error>(
      [&] { Removal bad(inventory, site, policy, {preview.review, latest, "review-12"}, Wait()); });
  auto held = policy;
  held.holds.insert("sunday");
  Reject<std::runtime_error>([&] { Removal bad(inventory, site, held, remove, Wait()); });
  {
    auto reader = Directory(site);
    Reject<std::system_error>([&] { Removal bad(inventory, site, policy, remove, Wait()); });
    assert(Verify(earlier.plan, kKey, *reader, Wait()).view.state == seven);
  }
  fs::rename(last, root / "lost");
  Reject<std::system_error>([&] { Removal bad(inventory, site, policy, remove, Wait()); });
  assert(!fs::exists(inventory.path / "expire-sunday"));
  fs::rename(root / "lost", last);

  // Stop after intent, after retirement, after unlinking the manifest
  // and after each private part. Every new owner starts from the review.
  for (int steps = 0; steps <= 4; ++steps) {
    if (steps == 1) {
      // The previous owner saved intent. A new restore cannot take the
      // receipt or join the maintenance window behind the owner's back.
      Reject<std::runtime_error>([&] { (void)inventory.Find("sunday"); });
      Reject<std::runtime_error>([&] { (void)inventory.List("fees"); });
    }
    if (steps > 0) {
      Reject<std::runtime_error>([&] { Removal stopped(inventory, site, held, remove, Wait()); });
      assert(inventory.Latest("fees")->plan.Through() == 21);
    }
    if (steps == 3) {
      // A foreign link at the exact part name cannot authorize deleting
      // the object behind it. Restore only the missing synthetic fixture.
      const auto first = path / "parts/0";
      fs::rename(first, root / "saved");
      fs::create_symlink(last, first);
      Removal stopped(inventory, site, policy, remove, Wait());
      stopped.Step(Wait());
      stopped.Step(Wait());
      Reject<std::runtime_error>([&] { stopped.Step(Wait()); });
      assert(stopped.Next() == Phase::kStopped && fs::is_symlink(first));
      fs::remove(first);
      fs::rename(root / "saved", first);
    }

    Removal job(inventory, site, policy, remove, Wait());
    Reject<std::system_error>([&] { (void)Directory(site); });
    Reject<std::system_error>([&] { (void)inventory.Find("sunday"); });
    assert(job.Next() == Phase::kRetire);
    for (int i = 0; i < steps; ++i) job.Step(Wait());
    assert(fs::exists(path / "retired") == (steps >= 1));
    assert(fs::exists(inventory.path / "expired-sunday") == (steps >= 1));
    assert(fs::exists(path / "manifest") == (steps < 2));
    assert(fs::exists(path / "parts/0") == (steps < 3));
    assert(fs::exists(path / "parts/1") == (steps < 4));
    assert(fs::exists(last));
    if (steps == 4) assert(job.Next() == Phase::kDone);
  }

  // A second completed delete cannot change the remaining recovery
  // point. A late upload cannot recreate the retired object names.
  {
    Removal again(inventory, site, policy, remove, Wait());
    while (again.Next() != Phase::kDone) again.Step(Wait());
    Reject<std::logic_error>([&] { again.Step(Wait()); });
  }
  auto reader = Directory(site);
  assert(!inventory.Find("sunday"));
  assert(inventory.List("fees").size() == 1 && inventory.Latest("fees")->plan.Through() == 21);
  assert(Verify(latest.plan, kKey, *reader, Wait()).view.state == kBook);
  Reject<std::system_error>([&] { StoreExact(*reader, {inventory.instance, "sunday", 0}, "late", Wait()); });
  Reject<std::system_error>([&] { (void)Verify(earlier.plan, kKey, *reader, Wait()); });
}

}  // namespace

int main() {
  auto pattern = (std::filesystem::temp_directory_path() / "review-removal.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  Run(pattern);
  std::filesystem::remove_all(pattern);
}
