// Can B and C read the saved fees with A and the archive offline?
// Each process owns one TLS route and one disk. Operator files control
// the drill. No process accepts clients or sends an external payment.
#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "receipts.hpp"

namespace {

namespace fs = std::filesystem;
namespace raft = quorumkit::raft;
using Peer = raft::Peer;
using namespace std::chrono_literals;

const std::vector<std::string> kAll{"a", "b", "c"};
constexpr auto kGroup = "fees-east";

// Keep serving packets while the operator checks another office. Stop
// the drill on a lost reply. Never repeat a membership change here.
class Drill {
 public:
  Drill(Peer& peer, registry::Book& book, std::string name, fs::path signals)
      : peer_(peer), book_(book), name_(std::move(name)), signals_(std::move(signals)), run_(signals_ / name_) {}

  void Grow() {
    while (!peer_.GetStatus().leader_ready) Step();
    if (book_.Total() != 9 || peer_.GetStatus().term != 3) throw std::runtime_error("Check the seed");

    Add("b", {"a"}, 4);
    while (!fs::exists(signals_ / "add-c")) Step();
    Add("c", {"a", "b"}, 6);
    (void)Membership(kAll);
    std::cout << "a ready at 6, total 9" << std::endl;
  }

  void Join() {
    if (book_.Total() != 0) throw std::runtime_error("Expected an empty learner");
    if (name_ == "b") Applied(4);
    Applied(6);

    while (!fs::exists(signals_ / "handoff")) Step();
    // Only the new leader proposes the drill payment. The other office
    // keeps processing its packets and learns the same committed entry.
    while (book_.Total() == 9) {
      if (peer_.GetStatus().leader_ready) {
        Read(9);
        Charge();
      } else {
        Step();
      }
    }
    Save();
  }

  void Return() {
    while (book_.Total() == 9) Step();
    Save();
  }

  void Restart() {
    if (book_.Total() != 10) throw std::runtime_error("Missing saved payment");
    while (fs::exists(run_)) {
      if (peer_.GetStatus().leader_ready) {
        Read(10);
        return;
      }
      peer_.Step(50ms);
    }
  }

  void Serve() {
    while (fs::exists(run_)) peer_.Step(50ms);
  }

 private:
  void Step() {
    if (!fs::exists(run_)) throw std::runtime_error("Stopped before the next receipt");
    peer_.Step(50ms);
  }

  raft::MembershipView Membership(const std::vector<std::string>& expected) {
    const auto read = peer_.ReadMembership(peer_.GetStatus().term);
    for (;;) {
      if (auto view = peer_.CheckMembership(read)) {
        if (view->group != kGroup || view->target || !view->voters.old_peers.empty() ||
            view->voters.peers != expected) {
          throw std::runtime_error("Check the applied voter lists");
        }
        return *view;
      }
      Step();
    }
  }

  void Add(const std::string& learner, const std::vector<std::string>& expected, uint64_t index) {
    const auto approved = Membership(expected);
    const auto change = peer_.AddVoter(learner, approved);
    for (;;) {
      if (auto receipt = peer_.CheckChange(change)) {
        if (receipt->group != kGroup || receipt->position.term != 3 || receipt->position.index != index) {
          throw std::runtime_error("Wrong membership receipt");
        }
        return;
      }
      Step();
    }
  }

  // With one election at A, the final entries are (3,4) and (3,6).
  // A different history needs an operator review before another edit.
  void Applied(uint64_t index) {
    while (!peer_.HasApplied({kGroup, {3, index}})) Step();
    if (book_.Total() != 9) throw std::runtime_error("Learner missed a payment");
    std::cout << name_ << " ready at " << index << ", total 9" << std::endl;
  }

  void Read(unsigned expected) {
    const auto roster = Membership(kAll);
    const auto read = peer_.BeginRead(roster.term);
    while (!peer_.CheckRead(read)) Step();
    if (book_.Total() != expected) throw std::runtime_error("Unexpected quorum read");
    std::cout << name_ << " quorum read " << book_.Total() << std::endl;
  }

  void Charge() {
    const auto write = peer_.QueueWrite(peer_.GetStatus().term, "\x2b\x01", Peer::Now() + 10000);
    const auto position = peer_.StartWrite(write);
    const auto saved = [&](const raft::LogPosition& applied) {
      if (applied.index != position.index || applied.term != position.term || book_.Total() != 10) {
        throw std::runtime_error("Missing drill payment");
      }
      return book_.Pay(43, 1);
    };
    while (!peer_.CheckWrite(write, saved)) Step();
  }

  void Save() {
    const auto reply = book_.Pay(41, 7);
    if (reply != 7 || book_.Total() != 10) throw std::runtime_error("Wrong retry");
    std::cout << name_ << " reply " << reply << ", total " << book_.Total() << std::endl;

    // Keep the suffix until A has caught up. Now all three voters can
    // take an ordinary local snapshot and restart from empty state.
    while (!fs::exists(signals_ / "snapshot")) Step();
    peer_.Snapshot(book_.Bytes());
    std::cout << name_ << " saved 10" << std::endl;
  }

  Peer& peer_;
  registry::Book& book_;
  std::string name_;
  fs::path signals_;
  fs::path run_;
};

}  // namespace

int main(int argc, char** argv) try {
  if (argc != 6) return 2;
  const std::string mode(argv[1]);
  const std::string name(argv[2]);
  const bool seed = name == "a";
  if (!seed && name != "b" && name != "c") return 2;
  const bool permitted = seed ? mode == "grow" || mode == "return" : mode == "join";
  if (!permitted && mode != "restart") return 2;
  if (!fs::exists(fs::path(argv[5]) / name)) throw std::runtime_error("Missing run file");

  registry::Book book;
  auto options = registry::Options(argv[3], kGroup, book, name);
  auto peer = mode == "join" ? Peer::JoinAsLearner(std::move(options)) : Peer::Reopen(std::move(options));
  peer.Connect(argv[4], 9000ms);

  Drill drill(peer, book, name, argv[5]);
  if (mode == "grow") drill.Grow();
  if (mode == "join") drill.Join();
  if (mode == "return") drill.Return();
  if (mode == "restart") drill.Restart();
  drill.Serve();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
