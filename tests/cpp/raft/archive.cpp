// The first upload stalls after one part. A saves a newer book. Finish
// the uploads in reverse order, then take both A and the queue offline.
#include <unistd.h>

#include <array>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "receipt.hpp"
#include "record.hpp"

namespace quorumkit::backup {
namespace {

namespace fs = std::filesystem;
using namespace std::chrono_literals;
constexpr Budget kBudget{256 * 1024 * 1024, 1024 * 1024};
const Source kFirst{"registry-2026", "first", "fees", "book/1", 2};
const Source kLater{"registry-2026", "later", "fees", "book/1", 3};

Deadline Wait() { return {Deadline::Clock::now() + 30s}; }

template <class Action>
void Refuses(Action action) {
  try {
    action();
    assert(false);
  } catch (const std::runtime_error&) {
  }
}

// The final Paxos slot can hold a checkpoint. A Raft snapshot must
// still leave room for the first surviving index in the signed field.
void CutBoundaries() {
  Plan plan{kFirst, "december", 1000, CheckpointCut{INT64_MAX, 1, {}}, 100, {}};
  plan.Check();
  assert(plan.Through() == INT64_MAX);
  const auto reject = [&](Cut cut) {
    plan.cut = cut;
    try {
      plan.Check();
      assert(false);
    } catch (const std::invalid_argument&) {
    }
  };
  reject(raft::LogPosition{1, INT64_MAX});
  reject(raft::LogPosition{0, 2});
  reject(CheckpointCut{3, 4, {}});
  reject(CheckpointCut{3, 0, {}});
  reject(CheckpointCut{1, 1, {}});
}

class Link : public Destination {
 public:
  explicit Link(Destination& store) : store_(store) {}

  bool offline = false;
  bool lost_manifest = false;
  unsigned read_backs = 0;
  enum class Interrupt { kNone, kBefore, kAfter };
  Interrupt interrupt = Interrupt::kNone;
  unsigned publications = 0;

  Creation Create(const Key& name, uint64_t size, const SourceRead& source, Deadline deadline) override {
    if (offline && name.part == 1) throw std::runtime_error("Second part stalled");
    if (!name.part) {
      ++publications;
      if (interrupt == Interrupt::kBefore) throw std::runtime_error("Lost before create");
    }

    const auto result = store_.Create(name, size, source, deadline);
    if (!name.part && interrupt == Interrupt::kAfter) throw std::runtime_error("Lost after create");
    if (!name.part && result == Creation::kCreated) {
      lost_manifest = true;
      return Creation::kUnknown;
    }
    return result;
  }

  void Open(const Key& name, uint64_t size, const Sink& sink, Deadline deadline) override {
    store_.Open(name, size, sink, deadline);
    if (!name.part) ++read_backs;
  }

 private:
  Destination& store_;
};

void Save(raft::peer::Endpoint& voter, raft::TimeMs now, const fs::path& spool, const Source& source,
          const std::string& command, const std::string& state) {
  raft::ReplicaView before;
  assert(!voter.driver().GetView(before));
  raft::LogPosition position;
  assert(!voter.driver().Submit(now, before.term, command, position));
  assert(voter.TakeUpdates().at(0).data == command);
  assert(!voter.SaveSnapshot(now, state));
  Copy copy(spool, source, kBudget);
  assert(copy.Pin(voter));
  copy.Step();
  copy.Step();
  assert(copy.Next() == Copy::Phase::kReady);
}

void CancelPublication(const fs::path& root, const fs::path& spool, const Plan& plan, Protection key) {
  using Phase = Transfer::Phase;
  for (const auto point : {Link::Interrupt::kNone, Link::Interrupt::kBefore, Link::Interrupt::kAfter}) {
    const auto path = root / std::to_string(static_cast<int>(point));
    fs::create_directory(path);
    auto site = Directory(path);
    Link link(*site);
    const Target target{"site-" + path.filename().string(), link, kBudget};
    {
      Transfer job(spool, plan, key, target, Wait());
      assert(job.Next() == Phase::kParts && job.VerifiedParts() == 0);
      Refuses([&] { Transfer other(spool, plan, key, target, Wait()); });
      job.Step(Wait());
      assert(job.Next() == Phase::kManifest && job.VerifiedParts() == 1);
      if (point != Link::Interrupt::kNone) {
        link.interrupt = point;
        Refuses([&] { job.Step(Wait()); });
        assert(job.Next() == Phase::kUncertain);
      }
      job.Cancel();
    }

    // The new owner must recover the cancellation before calling the
    // provider. A lost manifest reply allows reads of the original key.
    Transfer job(spool, plan, key, target, Wait());
    if (point == Link::Interrupt::kNone) {
      assert(job.Next() == Phase::kCanceled && !link.publications);
      try {
        job.Step(Wait());
        assert(false);
      } catch (const std::logic_error&) {
        assert(!link.publications);
      }
      continue;
    }

    assert(job.Next() == Phase::kReconcile && job.VerifiedParts() == 1);
    link.interrupt = Link::Interrupt::kNone;
    job.Step(Wait());  // Check the saved part before reading the manifest.
    if (point == Link::Interrupt::kBefore) {
      Refuses([&] { job.Step(Wait()); });
      assert(job.Next() == Phase::kReconcile && link.read_backs == 0);
    } else {
      job.Step(Wait());
      assert(job.Next() == Phase::kPublished && link.read_backs == 1);
    }
    assert(link.publications == 1);
  }

  // A completed destination's record cannot grant the canceled one
  // permission to publish. Reject an incomplete decision as well.
  auto canceled = Directory(root / "0");
  Link link(*canceled);
  const Target target{"site-0", link, kBudget};
  const auto records = spool / plan.source.job;
  const auto progress = records / "delivery-site-0";
  fs::copy_file(records / "delivery-site-2", progress, fs::copy_options::overwrite_existing);
  Refuses([&] { Transfer job(spool, plan, key, target, Wait()); });
  fs::resize_file(progress, 8);
  Refuses([&] { Transfer job(spool, plan, key, target, Wait()); });
  assert(!link.publications && !link.read_backs);
}

// A stalled source truncates the second range. Reuse the first part
// after a retry, then compare the read-back with an independent digest.
void StreamParts(const fs::path& spool, Protection key) {
  constexpr size_t page = 8 * 1024 * 1024;
  const auto image = OpenReady(spool, kFirst);
  assert(image && image->record->size() > page);
  const std::string_view record = *image->record;
  const auto digest = Hash(record);
  const Plan plan{kFirst, "test-only", 1000, image->view.snapshot.position, record.size(), {}};
  const auto path = spool / ".outbox/v1/registry-2026/first";

  bool short_read = true;
  const auto read = [&](uint64_t offset, size_t size) {
    assert((offset == 0 && size == page) || (offset == page && size == record.size() - page));
    return record.substr(offset, short_read && offset ? size - 1 : size);
  };
  const auto prepare = [&](Digest expected) {
    return detail::PrepareStream(spool, plan, {read, expected}, kBudget, key, Wait());
  };
  Refuses([&] { (void)prepare(digest); });
  assert(fs::is_regular_file(path / "parts/0") && !fs::exists(path / "manifest"));
  short_read = false;
  Refuses([&] { (void)prepare({}); });
  assert(fs::is_regular_file(path / "parts/1") && !fs::exists(path / "manifest"));
  const auto ready = prepare(digest);
  Refuses([&] { (void)prepare({}); });
  assert(prepare(digest).manifest == ready.manifest);

  auto files = Directory(spool / ".outbox");
  uint64_t bytes = 0;
  const auto check = [&](std::span<const char> block) {
    assert(std::string_view(block.data(), block.size()) == record.substr(bytes, block.size()));
    bytes += block.size();
  };
  assert(detail::VerifyStream(ready, key, *files, Wait(), check) == digest && bytes == record.size());
}

void Recover(const fs::path& root) {
  const auto disk = root / "voter";
  const auto spool = root / "queue";
  const auto site = root / "site";
  const Inventory inventory{root / "receipts", "west", kFirst.instance};
  fs::create_directory(inventory.path);
  fs::permissions(inventory.path, fs::perms::owner_all);
  fs::create_directory(spool);
  fs::permissions(spool, fs::perms::owner_all);
  fs::create_directory(site);
  auto destination = Directory(site);
  const std::array<unsigned char, 32> example{1, 7, 42};
  const Protection key{"test-only", example};
  std::string first = "7/41:7";
  first.resize(8 * 1024 * 1024 + 13, '\0');
  const std::string later = "9/41:7/42:9";

  Plan older, newer;
  {
    raft::peer::Endpoint voter({"fees", "a", {{"a"}, {}}}, {}, disk, true, "book/1", 0);
    const auto now = voter.driver().NextDeadline().value();
    assert(!voter.driver().Tick(now));
    Save(voter, now, spool, kFirst, "41:7", first);
    Refuses([&] { (void)Prepare(spool, kFirst, {1024, 1}, 1000, key, Wait()); });
    assert(!fs::exists(spool / ".outbox"));
    StreamParts(spool, key);
    older = Prepare(spool, kFirst, kBudget, 1000, key, Wait());
    assert(std::get<raft::LogPosition>(older.cut).index == 2 && older.image_bytes > first.size());

    Link link(*destination);
    link.offline = true;
    Refuses([&] { Upload(spool, older, key, {"west", link, kBudget}, Wait()); });
    const auto job = site / "v1/registry-2026/first";
    assert(fs::exists(job / "parts/0") && !fs::exists(job / "parts/1") && !fs::exists(job / "manifest"));
    Refuses([&] { (void)Verify(older, key, *destination, Wait()); });

    // A remote outage cannot hold the local voter or its next save.
    Save(voter, now, spool, kLater, "42:2", later);
    newer = Prepare(spool, kLater, kBudget, 2000, key, Wait());
    assert(std::get<raft::LogPosition>(newer.cut).index == 3);
  }
  fs::remove_all(disk);

  CancelPublication(root, spool, newer, key);
  Link resumed(*destination);
  const Target west{"west", resumed, kBudget};
  Upload(spool, newer, key, west, Wait());
  assert(resumed.lost_manifest && resumed.read_backs == 1);
  assert(!inventory.Find("later") && !inventory.Latest("fees"));
  Refuses([&] {
    (void)inventory.Confirm(newer, key, *destination, Wait(),
                            [](const auto&) { throw std::runtime_error("Missing result for request 41"); });
  });
  assert(!inventory.Find("later"));
  const auto check_later = [&](const auto& image) { assert(image.state == later); };
  const auto confirmed = inventory.Confirm(newer, key, *destination, Wait(), check_later);
  const auto retried = inventory.Confirm(newer, key, *destination, Wait(), check_later);
  assert(confirmed.confirmed_ms == retried.confirmed_ms && confirmed.plan.manifest == retried.plan.manifest);

  // No new reservation is needed for an already complete retry set.
  const auto again = Prepare(spool, kFirst, {1024, 1}, 1000, key, Wait());
  assert(again.manifest == older.manifest);
  Refuses([&] { (void)Prepare(spool, kFirst, kBudget, 1001, key, Wait()); });
  {
    Transfer restarted(spool, again, key, west, Wait());
    assert(restarted.Next() == Transfer::Phase::kParts && restarted.VerifiedParts() == 1);
    while (restarted.Next() != Transfer::Phase::kPublished) restarted.Step(Wait());
  }
  Upload(spool, older, key, west, Wait());
  assert(resumed.read_backs == 3);
  const auto late =
      inventory.Confirm(again, key, *destination, Wait(), [&](const auto& image) { assert(image.state == first); });
  assert(late.plan.Through() == 2 && inventory.Find("later")->plan.Through() == 3);

  const auto missing = spool / ".outbox/v1/registry-2026/first/parts/1";
  assert(fs::remove(missing));
  Refuses([&] { (void)Prepare(spool, kFirst, kBudget, 1000, key, Wait()); });
  assert(!fs::exists(missing));
  fs::remove_all(spool);

  // Use only the selected plan, recovery key and destination. A late
  // completion cannot change the book identified by the newer plan.
  const Inventory independent{root / "receipts", "west", "registry-2026"};
  const Inventory different{inventory.path, "west", inventory.instance, PaxosGroup{}};
  Refuses([&] { (void)different.Find("first"); });
  Refuses([&] { (void)different.Latest("fees"); });
  const auto selected = independent.Latest("fees");
  assert(selected && selected->confirmed_ms == confirmed.confirmed_ms);
  assert(Verify(selected->plan, key, *destination, Wait()).view.state == later);
  assert(Verify(independent.Find("first")->plan, key, *destination, Wait()).view.state == first);
  auto wrong = newer;
  wrong.manifest = older.manifest;
  Refuses([&] { (void)Verify(wrong, key, *destination, Wait()); });
  wrong = newer;
  ++std::get<raft::LogPosition>(wrong.cut).index;
  Refuses([&] { (void)Verify(wrong, key, *destination, Wait()); });

  const auto part = site / "v1/registry-2026/first/parts/1";
  std::fstream file(part, std::ios::binary | std::ios::in | std::ios::out);
  const auto byte = file.get();
  file.seekp(0);
  file.put(static_cast<char>(byte ^ 1));
  file.close();
  assert(file);
  Refuses([&] { (void)Verify(older, key, *destination, Wait()); });
  assert(Verify(newer, key, *destination, Wait()).view.state == later);

  // A valid receipt for an older cut cannot stand in for the latest.
  const Inventory east{inventory.path, "east", inventory.instance};
  Refuses([&] { (void)east.Find("later"); });
  fs::copy_file(inventory.path / "receipt-first", inventory.path / "receipt-later",
                fs::copy_options::overwrite_existing);
  Refuses([&] { (void)independent.Find("later"); });
  Refuses([&] { (void)independent.Latest("fees"); });
  std::ofstream(inventory.path / "receipt-first", std::ios::app) << "extra";
  Refuses([&] { (void)independent.Find("first"); });
}

}  // namespace
}  // namespace quorumkit::backup

int main() {
  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-archive.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  quorumkit::backup::CutBoundaries();
  quorumkit::backup::Recover(pattern);
  std::filesystem::remove_all(pattern);
}
