// The worker starts copying a fee of 7. A takes a second cut at 9.
// Which book will the first job recover after A closes?
#include <unistd.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "queue.hpp"

namespace {

namespace fs = std::filesystem;
namespace raft = quorumkit::raft;
using quorumkit::backup::Budget;
using quorumkit::backup::Copy;
using quorumkit::backup::OpenReady;
using quorumkit::backup::Source;

constexpr Budget kBudget{256 * 1024 * 1024, 1024 * 1024};
const Source kFirst{"registry-2026", "first", "fees", "book/1", 2};
const Source kLater{"registry-2026", "later", "fees", "book/1", 3};

template <class Error, class Action>
void Refuses(Action action) {
  try {
    action();
    assert(false);
  } catch (const Error&) {
  }
}

void Limits(const fs::path& spool) {
  for (const Budget budget : {Budget{1024, 1}, Budget{UINT64_MAX, UINT64_MAX}}) {
    try {
      Copy job(spool, kFirst, budget);
      assert(false);
    } catch (const std::system_error& error) {
      assert(error.code() == std::errc::no_space_on_device);
    }
  }
  auto invalid = kFirst;
  invalid.job = "../escaped";
  Refuses<std::invalid_argument>([&] { Copy job(spool, invalid, kBudget); });
  assert(fs::is_empty(spool));
}

void Detach(const fs::path& spool, const fs::path& disk) {
  using Phase = Copy::Phase;
  {
    raft::peer::Endpoint a({"fees", "a", {{"a"}, {}}}, {}, disk, true, "book/1", 0);
    Copy waiting(spool, kFirst, kBudget);
    assert(!waiting.Pin(a) && waiting.Next() == Phase::kNotReady);
    assert(!OpenReady(spool, kFirst));
    Copy first(spool, kFirst, kBudget);
    Refuses<std::system_error>([&] { Copy duplicate(spool, kLater, kBudget); });
    const auto now = a.driver().NextDeadline().value();
    assert(!a.driver().Tick(now));
    raft::ReplicaView view;
    assert(!a.driver().GetView(view));
    raft::LogPosition fee;
    assert(!a.driver().Submit(now, view.term, "41:7", fee));
    assert(a.TakeUpdates().at(0).data == "41:7");
    assert(!a.SaveSnapshot(now, "7/41:7"));
    assert(first.Pin(a) && first.Next() == Phase::kPinned);
    Refuses<std::logic_error>([&] { (void)first.Pin(a); });

    // The owner can move on while the worker holds the earlier bytes.
    assert(!a.driver().Submit(now, view.term, "42:2", fee));
    assert(a.TakeUpdates().at(0).data == "42:2");
    assert(!a.SaveSnapshot(now, "9/41:7/42:9"));
    first.Step();
    assert(first.Next() == Phase::kCopied && !fs::exists(spool / "first/ready"));
    first.Step();
    assert(first.Next() == Phase::kReady);
    Refuses<std::logic_error>([&] { first.Step(); });

    auto interrupted = kLater;
    interrupted.job = "partial";
    {
      Copy partial(spool, interrupted, kBudget);
      assert(partial.Pin(a));
      partial.Step();
    }
    assert(!OpenReady(spool, interrupted));
    Refuses<std::system_error>([&] { Copy again(spool, interrupted, kBudget); });

    auto damaged = kLater;
    damaged.job = "damaged";
    Copy failed(spool, damaged, kBudget);
    assert(failed.Pin(a));
    failed.Step();
    std::ofstream(spool / "damaged/image", std::ios::app) << "torn";
    Refuses<std::system_error>([&] { failed.Step(); });
    assert(failed.Next() == Phase::kFailed && !OpenReady(spool, damaged));

    Copy later(spool, kLater, kBudget);
    assert(later.Pin(a));
    later.Step();
    later.Step();
  }

  fs::remove_all(disk);
  auto older = OpenReady(spool, kFirst);
  auto newer = OpenReady(spool, kLater);
  assert(older && older->view.state == "7/41:7" && older->view.snapshot.position.index == 2);
  assert(newer && newer->view.state == "9/41:7/42:9" && newer->view.snapshot.position.index == 3);
  assert(older->view.snapshot.voters.peers == std::vector<std::string>{"a"});
  Refuses<std::system_error>([&] { Copy again(spool, kFirst, kBudget); });
}

void CheckMarker(const fs::path& spool) {
  // Independent encoding of book/1 at term 2, index 2. The last 64
  // bytes are hashlib.sha3_512 of the 66-byte QKRI record, without the
  // outer length used by the file store.
  std::ifstream in(spool / "first/ready", std::ios::binary);
  std::string hex;
  constexpr char digits[] = "0123456789abcdef";
  for (int byte; (byte = in.get()) != EOF;) {
    hex.push_back(digits[byte >> 4]);
    hex.push_back(digits[byte & 15]);
  }
  assert(in.eof() && !in.bad());
  assert(hex ==
         "00000089514b424a010000000d72656769737472792d323032360000000566697273740000000466"
         "65657300000006626f6f6b2f31000000000000000200000000000000020000000000000042bd4df7"
         "b4ed86db3b142d2181a57af4b225eb695b21b167564447acabf95bbb84578936f172851f1f1dc757"
         "eba8fc8bfa48bd1a13732bc135ef6a2178daaa94e8");
}

void WrongGeneration(const fs::path& spool) {
  auto changed = kFirst;
  changed.instance = "replacement";
  Refuses<std::runtime_error>([&] { (void)OpenReady(spool, changed); });
  changed = kFirst;
  changed.minimum_index = 3;
  Refuses<std::runtime_error>([&] { (void)OpenReady(spool, changed); });

  // Both records have valid checksums. The marker names just one.
  fs::copy_file(spool / "later/image", spool / "first/image", fs::copy_options::overwrite_existing);
  Refuses<std::runtime_error>([&] { (void)OpenReady(spool, kFirst); });
  fs::remove(spool / "first/image");
  Refuses<std::runtime_error>([&] { (void)OpenReady(spool, kFirst); });
  fs::create_symlink(spool / "later/image", spool / "first/image");
  Refuses<std::runtime_error>([&] { (void)OpenReady(spool, kFirst); });
  Refuses<std::runtime_error>([&] { Copy bad(spool, {"group", "next", "fees", "book/1", 1}, kBudget); });
  assert(OpenReady(spool, kLater)->view.state == "9/41:7/42:9");
}

}  // namespace

int main() {
  auto pattern = (fs::temp_directory_path() / "quorumkit-queue.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  const fs::path root(pattern);
  const auto spool = root / "copies";
  fs::create_directory(spool);
  fs::permissions(spool, fs::perms::owner_all);
  Limits(spool);
  Detach(spool, root / "voter");
  CheckMarker(spool);
  WrongGeneration(spool);
  fs::remove_all(root);
}
