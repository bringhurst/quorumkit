// Send Alice's fee to a separate TLS endpoint. Close both connections
// and remove the source data before starting the reader.
#include <unistd.h>

#include <array>
#include <cassert>
#include <filesystem>
#include <future>
#include <thread>

#include "destination_contract.hpp"
#include "receipt.hpp"
#include "remote.hpp"

namespace {

namespace backup = quorumkit::backup;
namespace fs = std::filesystem;
using namespace std::chrono_literals;
const backup::Source kSource{"registry-2026", "morning", "fees", "book/1", 2};
constexpr backup::Budget kSpace{256 << 20, 64 << 20};
const backup::Inventory kInventory{"receipts", "west", kSource.instance};
constexpr std::array<unsigned char, 32> kExample{42};
const backup::Protection kKey{"fixture", kExample};

backup::Deadline Wait() { return {backup::Deadline::Clock::now() + 5s}; }

void Check(const quorumkit::raft::peer::ImageView& image) {
  assert(image.snapshot.position.index == 2);
  assert(image.state == "7/41:7");
}

template <class Action>
void WithServer(Action action) {
  std::promise<void> listening;
  auto ready = listening.get_future();
  std::exception_ptr failure;
  std::jthread server([&](std::stop_token stop) {
    bool started = false;
    try {
      auto disk = backup::Directory("site");
      backup::Serve({kSource.instance, "London", "b", 3000}, "New York", "Chicago", *disk, stop, [&] {
        started = true;
        listening.set_value();
      });
    } catch (...) {
      failure = std::current_exception();
      if (!started) listening.set_exception(failure);
    }
  });

  ready.get();
  action();
  server.request_stop();
  server.join();
  if (failure) std::rethrow_exception(failure);
}

void Save() {
  using namespace quorumkit::raft;
  peer::Endpoint voter({"fees", "a", {{"a"}, {}}}, {}, "voter", true, "book/1", 0);
  const auto now = voter.driver().NextDeadline().value();

  assert(!voter.driver().Tick(now));
  ReplicaView view;
  assert(!voter.driver().GetView(view));

  LogPosition fee;
  assert(!voter.driver().Submit(now, view.term, "41:7", fee));
  assert(voter.TakeUpdates().at(0).data == "41:7");
  assert(!voter.SaveSnapshot(now, "7/41:7"));

  backup::Copy job("queue", kSource, kSpace);
  assert(job.Pin(voter));
  job.Step();
  job.Step();
}

void Send() {
  auto remote = backup::Remote({kSource.instance, "New York", "a", 3000}, "London");
  backup::test::Contract(*remote, kSource.instance);
  backup::test::Refuses<std::invalid_argument>(
      [&] { backup::StoreExact(*remote, {"previous", "morning", 0}, "7", Wait()); });

  const auto plan = backup::Prepare("queue", kSource, kSpace, 1000, kKey, Wait());
  backup::Upload("queue", plan, kKey, {"west", *remote, kSpace}, Wait());
  const auto receipt = kInventory.Confirm(plan, kKey, *remote, Wait(), Check);
  assert(receipt.plan.Through() == 2);
}

void Recover() {
  auto reader = backup::Remote({kSource.instance, "Chicago", "c", 3000}, "London");
  const auto receipt = kInventory.Find(kSource.job);
  assert(receipt && receipt->destination == "west");
  const auto recovered = backup::Verify(receipt->plan, kKey, *reader, Wait());
  Check(recovered.view);

  // The recovery identity has read access only, even to a fresh job.
  try {
    backup::StoreExact(*reader, {kSource.instance, "other", 0}, "x", Wait());
    assert(false);
  } catch (const std::system_error& error) {
    assert(error.code() == std::errc::permission_denied);
  }
  assert(!fs::exists("site/v1/registry-2026/other"));
}

}  // namespace

int main() {
  // Work only inside a private copy of the synthetic TLS fixture.
  const auto original = fs::current_path();
  auto pattern = (fs::temp_directory_path() / "quorumkit-site.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  const fs::path root(pattern);

  for (const auto* peer : {"a", "b", "c"}) {
    fs::copy(original / peer, root / peer, fs::copy_options::recursive);
  }
  fs::current_path(root);
  for (const auto* directory : {"site", "queue", "receipts"}) {
    assert(fs::create_directory(directory));
    fs::permissions(directory, fs::perms::owner_all);
  }

  Save();
  WithServer(Send);

  fs::remove_all("voter");
  fs::remove_all("queue");
  fs::remove_all("a");
  WithServer(Recover);

  fs::current_path(original);
  fs::remove_all(root);
}
