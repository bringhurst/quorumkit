// Lose A's process during each joint change. Can the controller finish
// both promotions without calling ChangeVoters twice? Each endpoint has
// a real directory. The network delivers one batch on a virtual clock.
#include <cstdlib>
#include <iostream>
#include <map>

#include "controller.hpp"
#include "recovery_book.hpp"

namespace {

using namespace drill;
using namespace recovery;
using raft::peer::Endpoint;
using raft::peer::Update;

struct Desk {
  std::unique_ptr<Endpoint> voter;
  std::string book;
};

class Office {
 public:
  explicit Office(fs::path root) : root_(std::move(root)), ticket_(Prepare()) {}

  void Run() {
    Open("a", false);
    Elect("a");
    RejectOldPacket();
    Promote("b", Action::kStartFirst, Action::kPromoteFirst);
    Promote("c", Action::kStartSecond, Action::kPromoteSecond);
    assert(lost_reply_ && interrupted_copy_ && joint_crashes_ == 2);

    // Keep both A and the archive offline through the new election.
    Start(Action::kStopSeed, "a");
    desks_.erase("a");
    Elect("b");
    Finish(Action::kStopSeed, "b", "handoff");
    Start(Action::kReturnSeed, "b");
    Open("a", false);
    Finish(Action::kReturnSeed, "b", "seed-restored");

    Start(Action::kReconcile, "b");
    Finish(Action::kReconcile, "b", "fees-checked");
    Start(Action::kRelease, "b");
    Finish(Action::kRelease, "b", "routes-checked");
    assert(Owner().Released());
  }

 private:
  Ticket Prepare() {
    const auto approval = Approve(root_);
    const auto workspace = Private(root_ / "restore");
    const auto ticket = approval.Issue(workspace);
    {
      auto site = backup::Directory(root_ / "site");
      auto claim = Claim::Create(workspace, approval, kBudget);
      claim.Download(kKey, *site, kBudget, Wait(), CheckSource);
      Seed seed(std::move(claim), {"fees-east", "a", "receipts/1", kBudget});
      CheckSource(seed.Source());
      seed.Begin(Seed::Mode::kCreate);
      seed.Build();
      assert(seed.Reopen() == kBook && seed.Publish().target.index == 1);
    }
    fs::remove_all(root_ / "site");
    auto claim = Claim::Resume(workspace, ticket);
    auto controller = Controller::Create(Private(root_ / "control"), claim, kBudget);
    assert(!controller.Released());
    return ticket;
  }

  Controller Owner() const { return Controller::Resume(root_ / "control", ticket_, kBudget); }

  void Open(const std::string& name, bool create) {
    const auto disk = name == "a" ? root_ / "restore/seed" : root_ / name;
    assert(fs::exists(disk) != create);
    const raft::ReplicaConfig config{"fees-east", name, {}};
    auto& desk = desks_[name];
    desk = {};
    desk.voter = std::make_unique<Endpoint>(config, raft::DriverOptions{}, disk.string(), create, "receipts/1", now_);
    if (desk.voter->Pending()) {
      assert(!create && Activate(desk).empty());
    }
    if (create) assert(View(name).voters.peers.empty() && desk.book.empty());
  }

  std::string Activate(Desk& desk) const {
    const auto* pending = desk.voter->Pending();
    assert(pending && pending->State() == kBook && pending->snapshot.position.index == 1);
    std::string candidate(pending->State());
    auto reply = desk.voter->Prepared(now_, pending->ticket);
    const auto work = desk.voter->TakeUpdates();
    assert(work.size() == 1 && work.front().kind == Update::Kind::kSnapshot);
    desk.book = std::move(candidate);
    return reply;
  }

  Endpoint& Voter(const std::string& name) const { return *desks_.at(name).voter; }

  raft::ReplicaView View(const std::string& name) const {
    raft::ReplicaView view;
    assert(!Voter(name).driver().GetView(view));
    return view;
  }

  void RejectOldPacket() {
    // Deliver a real pre-vote from another history under a known name.
    // Its group must fail before the term or application can change.
    Endpoint old({"fees", "b", {{"a", "b"}, {}}}, {}, "", true, "receipts/1", 0);
    assert(!old.driver().Tick(old.driver().NextDeadline().value()));
    const auto packets = old.TakeRequests();
    assert(packets.size() == 1 && packets.front().peer == "a");
    const auto term = View("a").term;
    Reject<std::system_error>([&] { Voter("a").Receive(now_, "b", packets.front().packet); });
    assert(View("a").term == term && desks_.at("a").book == kBook);
  }

  std::string Deliver(const std::string& from, const raft::peer::Call& call) {
    if (!desks_.contains(call.peer)) return {};
    auto& desk = desks_.at(call.peer);
    auto reply = desk.voter->Receive(now_, from, call.packet);
    if (!desk.voter->Pending()) return reply;
    assert(call.kind == raft::RequestKind::kSnapshot && reply.empty());

    if (call.peer == "c" && !interrupted_copy_) {
      // The private candidate disappears before publication. Reuse C's
      // existing learner disk and let A retry through its usual timer.
      interrupted_copy_ = true;
      Open("c", false);
      assert(desk.book.empty());
      return {};
    }
    reply = Activate(desk);
    if (call.peer == "b" && !lost_reply_) {
      // B published and activated the image. Lose the reply and reopen
      // from the disk before the leader can try that position again.
      lost_reply_ = true;
      Open("b", false);
      assert(desk.book == kBook);
      return {};
    }
    return reply;
  }

  // Stop the owner after the new voter saves the joint entry. Withhold
  // every acknowledgment of that entry so the final list cannot follow.
  bool Drive(const std::string& name, std::string_view stop_at = {}) {
    assert(++turns_ < 2000);
    auto& voter = Voter(name);
    auto calls = voter.TakeRequests();
    if (calls.empty()) {
      now_ = std::max(now_ + 1, voter.driver().NextDeadline().value());
      assert(!voter.driver().Tick(now_));
      calls = voter.TakeRequests();
    }
    for (const auto& call : calls) {
      const auto reply = Deliver(name, call);
      if (!stop_at.empty() && !View(call.peer).voters.old_peers.empty()) {
        if (call.peer == stop_at) {
          assert(!View(name).voters.old_peers.empty());
          ++joint_crashes_;
          return true;
        }
        continue;
      }
      assert(!voter.Complete(now_, call.peer, call.id, reply));
    }
    return false;
  }

  void Elect(const std::string& name) {
    while (!View(name).leader_ready) Drive(name);
  }

  Reading Read(const std::string& name) {
    auto& driver = Voter(name).driver();
    raft::MembershipRead ticket;
    assert(!driver.BeginMembershipRead(now_, View(name).term, ticket));
    Reading reading{name, {}, {}};
    std::error_code error;
    while ((error = driver.CheckMembershipRead(ticket, reading.view)) == std::errc::resource_unavailable_try_again) {
      Drive(name);
    }
    assert(!error && reading.view.voters.old_peers.empty() && !reading.view.target);
    for (const auto& peer : reading.view.voters.peers) {
      if (!desks_.contains(peer)) continue;
      while (View(peer).applied < reading.view.applied) Drive(name);
      const auto& desk = desks_.at(peer);
      assert(desk.voter->TakeUpdates().empty() && desk.book == kBook);
      reading.ready.push_back({peer, View(peer).applied, backup::Hash(desk.book)});
    }
    return reading;
  }

  void Start(Action action, const std::string& leader) {
    auto owner = Owner();
    assert(!owner.Released() && owner.Next() == action);
    owner.Begin(action, Read(leader));
  }

  void Finish(Action action, const std::string& leader, const char* record) {
    const auto reading = Read(leader);
    auto owner = Owner();
    assert(!owner.Released() && owner.Pending());
    assert(owner.Finish(action, reading, {record, {}}) == Review::kConfirmed);
  }

  void RequireBoth() {
    // C has an empty disk. It cannot stand in for B in [A,B].
    desks_.erase("b");
    raft::MembershipRead read;
    auto& driver = Voter("a").driver();
    assert(!driver.BeginMembershipRead(now_, View("a").term, read));
    Drive("a");
    raft::MembershipView view;
    assert(driver.CheckMembershipRead(read, view) == std::errc::resource_unavailable_try_again);
    assert(!Owner().Released());
    Open("b", false);
  }

  void Promote(const std::string& peer, Action start, Action promote) {
    Start(start, "a");
    Open(peer, true);
    Finish(start, "a", "empty-disk");
    if (peer == "c") RequireBoth();

    auto before = Read("a");
    auto target = before.view.voters.peers;
    target.push_back(peer);
    Owner().Begin(promote, before);
    assert(!Voter("a").driver().ChangeVoters(now_, before.view, target));
    while (!Drive("a", peer)) {
    }
    Open("a", false);
    assert(!View("a").voters.old_peers.empty());
    Reject<std::logic_error>([&] { Owner().Begin(promote, before); });
    Elect("a");
    while (View("a").changing_voters || View("a").applied < View("a").configuration_index) Drive("a");
    Finish(promote, "a", "observed-final-voters");
    assert(!Owner().Result(promote)->change);
  }

  fs::path root_;
  Ticket ticket_;
  std::map<std::string, Desk> desks_;
  raft::TimeMs now_ = 0;
  size_t turns_ = 0;
  int joint_crashes_ = 0;
  bool lost_reply_ = false;
  bool interrupted_copy_ = false;
};

}  // namespace

int main() {
  auto name = (std::filesystem::temp_directory_path() / "seed-handoff.XXXXXX").string();
  assert(mkdtemp(name.data()));
  Office(name).Run();
  std::cout << "Two joint restarts, two lost promotion replies, one release\n";
  std::filesystem::remove_all(name);
}
