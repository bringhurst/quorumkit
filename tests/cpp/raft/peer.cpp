#include "quorumkit/raft/peer.hpp"

#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <stdexcept>
#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "quorumkit/raft/capture.hpp"
#include "quorumkit/raft/driver.hpp"

// A saves an edit. What if B loses power before learning the commit?
// Let A ask again after B restarts. See Raft, sections 5.3 and 7.
namespace {

using quorumkit::raft::AppliedData;
using quorumkit::raft::LogPosition;
using quorumkit::raft::Peer;

static_assert(!std::is_copy_constructible_v<Peer>);
static_assert(!std::is_move_constructible_v<Peer>);
static_assert(!std::is_copy_assignable_v<Peer>);
static_assert(!std::is_move_assignable_v<Peer>);
static_assert(!std::is_default_constructible_v<Peer::Ticket>);

const std::string kEdit("A\0\xff", 3);

template <class Error, class Call>
void Refuses(Call call) {
  try {
    call();
    assert(false);
  } catch (const Error&) {
  }
}

// Every byte string is a valid sign. Hold the candidate away from
// the live board until the driver confirms the cut.
Peer::PrepareRestore Sign(std::function<void(AppliedData)> display) {
  return [display](AppliedData image) {
    return [display, saved = std::move(image)]() mutable { display(std::move(saved)); };
  };
}

void SnapshotSizes(const std::filesystem::path& path) {
  constexpr size_t limit = 64 * 1024 * 1024;
  int total = 0;
  auto apply = [&](AppliedData entry) {
    assert(entry.data == "1");
    ++total;
  };
  auto load = Sign([&](AppliedData image) {
    assert(image.position.index == 4 && image.data.size() == limit);
    assert(image.data.find_first_not_of(char{3}) == std::string::npos);
    total = 3;
  });
  Peer::Options options{"fees", "a", path, apply, load, "totals/1"};
  {
    auto a = Peer::Create(options, {"a"}, 0);
    const auto now = a.GetStatus().deadline_ms;
    a.Tick(now);
    const auto term = a.GetStatus().term;
    for (const size_t size : {size_t{0}, size_t{1}, limit - 1, limit}) {
      a.Snapshot(std::string(size, static_cast<char>(total)), now);
      (void)a.Propose(term, "1", now);
    }

    for (const size_t size : {limit + 1, size_t{68} * 1024 * 1024}) {
      try {
        a.Snapshot(std::string(size, static_cast<char>(total)), now);
        assert(false);
      } catch (const std::length_error& error) {
        assert(error.what() == "Snapshot state: " + std::to_string(size) + " bytes, limit 67108864");
      }
      assert(total == 4 && a.Progress().last_update.value().index == 5);
    }
    assert(a.Propose(term, "1", now).index == 6 && total == 5);

    const auto batch = a.TakeSnapshotSaves();
    assert(!batch.dropped && batch.records.size() == 6 && a.TakeSnapshotSaves().records.empty());
    const auto& saved = batch.records.at(3);
    assert(saved.result == Peer::SaveResult::kComplete && saved.cut.value().index == 4);
    assert(saved.trigger == quorumkit::raft::SnapshotPlan::Action::kManual);
    assert(saved.owner_ms == now && saved.state_bytes == limit && saved.image_bytes > limit);
    assert(saved.elapsed >= saved.encode + saved.publish);
    assert(a.LatestSnapshotSave().value().result == Peer::SaveResult::kTooLarge);
  }

  total = 0;
  auto a = Peer::Reopen(options, 0);
  assert(total == 3 && !a.LatestSnapshotSave());
  using quorumkit::raft::SnapshotCheck;
  using Action = quorumkit::raft::SnapshotPlan::Action;
  const quorumkit::raft::SnapshotPolicy policy{.max_age_ms = 10};
  const auto now = a.GetStatus().deadline_ms;
  const auto opening = a.PlanSnapshot(policy, SnapshotCheck::kRoutine, now);
  assert(opening.action == Action::kUnchanged && !opening.Due());
  assert(opening.usage.waiting.entries == 2 && opening.usage.waiting.bytes == 50);
  a.Tick(now);
  assert(total == 5 && a.Progress().last_update.value().index == 6);
  const auto replayed = a.GetDiagnostics();
  assert(replayed.log.value().snapshot.value().index == 4 && replayed.log->first_index == 5);
  assert(replayed.last_restore.value().index == 4 && replayed.last_update.value().index == 6);
  const auto due = a.PlanSnapshot(policy, SnapshotCheck::kRoutine, now);
  assert(due.action == Action::kRecovered && due.Due());
  assert(due.usage.since_snapshot.bytes == 74 && due.usage.since_snapshot.entries == 3);
  assert(due.usage.changes.value().latest_index == 6 && !due.usage.changes->oldest_ms);
  Refuses<std::invalid_argument>([&] { (void)a.PlanSnapshot({.min_gap = 0}, SnapshotCheck::kManual, now); });
  assert(!a.LatestSnapshotSave() && a.GetStatus().applied == 7);
}

// The worker starts with 7. Let the owner apply 2 before the worker
// returns. Only the job that sees both fees can publish through index 3.
void FreezeBook(const std::filesystem::path& path) {
  using Pool = quorumkit::raft::SnapshotPool;
  using Check = quorumkit::raft::SnapshotCheck;
  using Action = quorumkit::raft::SnapshotPlan::Action;
  static_assert(std::is_nothrow_move_constructible_v<Pool::Ticket>);
  static_assert(!std::is_copy_constructible_v<Pool::Ticket>);
  static_assert(!std::is_default_constructible_v<Pool::Wait>);

  const Pool pool({1, 1 << 20, 1 << 20, 4096});
  std::optional<Pool::Wait> bob;
  Refuses<std::invalid_argument>([] { Pool bad({1, 1 << 20, 1 << 20, 4096, quorumkit::raft::SnapshotRate{0, 0}}); });
  int total = 0;
  auto apply = [&](AppliedData entry) { total += std::stoi(entry.data); };
  auto load = Sign([&](AppliedData image) { total = std::stoi(image.data); });
  Peer::Options options{"fees", "a", path, apply, load, "total/1"};
  {
    auto a = Peer::Create(options, {"a"}, 0);
    const auto now = a.GetStatus().deadline_ms;
    a.Tick(now);
    const auto term = a.GetStatus().term;
    const auto first = a.Propose(term, "7", now);
    Pool::Request request{{.max_age_ms = 10}, Check::kRoutine, 8, 256, 4096, 4096, now + 100, 1 << 20};
    const auto reserve = [&] { return pool.Reserve(a, request, now); };
    const auto skip = [&] { return std::get<Pool::Skipped>(reserve()); };
    const auto start = [&] { return std::get<Pool::Ticket>(reserve()); };
    const auto wait = skip();
    assert(wait.reason == Pool::Reason::kWait && wait.retry_ms == now + 10);
    request.grace = {0, 4096};
    Refuses<std::invalid_argument>([&] { (void)reserve(); });
    request.grace = {50, 4096};
    request.check = Check::kManual;
    request.free_bytes.reset();
    assert(skip().reason == Pool::Reason::kUnknownSpace);
    request.free_bytes = 1 << 20;

    std::promise<void> resume;
    auto worker = std::async(std::launch::async, [job = start(), frozen = total, go = resume.get_future()]() mutable {
      go.wait();
      return std::pair{std::move(job), std::to_string(frozen)};
    });
    const auto joined = Pool::Ask(a, 0, now);
    assert(joined.place == Pool::Place::kJoin && !joined.base && joined.wanted == first.index);
    bob = joined.wait;
    assert(bob.value().Target() == first.index);

    const auto later = a.Propose(term, "2", now);
    const auto carol = Pool::Ask(a, later.index, now);
    assert(carol.place == Pool::Place::kDefer && carol.wait.value().Target() == later.index);
    assert(total == 9 && skip().reason == Pool::Reason::kRunning);
    Refuses<Peer::Busy>([&] { a.Snapshot("9", now); });
    resume.set_value();
    {
      auto [job, state] = worker.get();
      assert(state == "7" && job.Index() == first.index && job.Trigger() == Action::kManual);
      assert(!job.Publish(a, state, now));
      Refuses<std::logic_error>([&] { (void)job.Publish(a, state, now); });
      assert(skip().reason == Pool::Reason::kRunning);
    }
    assert(!a.LatestSnapshotSave());
    const auto retry = Pool::Check(a, *bob, now);
    assert(retry.place == Pool::Place::kReady && retry.wanted == later.index);
    assert(retry.wait.value().Target() == first.index);
    request.minimum = retry.wanted;

    // Unwinding on the worker must also free the slot.
    struct BadCodec {};
    Refuses<BadCodec>([&] {
      std::async(std::launch::async, [job = start()] {
        assert(job.Index() == 3);
        throw BadCodec{};
      }).get();
    });
    Refuses<std::length_error>([&] {
      auto job = start();
      (void)job.Publish(a, "too large", now);
    });
    {
      auto job = start();
      std::thread other([&] {
        Refuses<std::logic_error>([&] { (void)reserve(); });
        Refuses<std::logic_error>([&] { (void)job.Publish(a, "9", now); });
      });
      other.join();
      const auto cut = job.Publish(a, std::to_string(total), now).value();
      assert(cut.index == later.index && cut.term == later.term);
    }
    const auto covered = skip();
    assert(covered.reason == Pool::Reason::kUnchanged && covered.base == later.index);
    for (auto wait : {*bob, carol.wait.value()}) {
      const auto done = Pool::Check(a, wait, now);
      assert(done.place == Pool::Place::kCovered && !done.wanted && !done.wait);
      assert(done.base.value().index == later.index && done.base->term == later.term);
    }
    assert(a.TakeSnapshotSaves().records.size() == 1);
  }

  total = 0;
  auto reopened = Peer::Reopen(options, 0);
  assert(total == 9 && reopened.GetDiagnostics().last_restore.value().index == 3);
  Refuses<std::invalid_argument>([&] { (void)Pool::Check(reopened, bob.value(), 0); });
  assert(Pool::Ask(reopened, 2, 0).place == Pool::Place::kCovered);
}

void One(const std::filesystem::path& path) {
  std::string sign;
  auto update = [&](AppliedData entry) { sign = std::move(entry.data); };
  Peer::Options options{"registry", "a", path, update, Sign(update), "sign/1"};

  Refuses<std::invalid_argument>([&] { Peer::Create(options, {}); });
  Refuses<std::invalid_argument>([&] { Peer::Create(options, {"a", "a"}); });
  Refuses<std::invalid_argument>([&] { Peer::Create(options, {"a", kEdit}); });
  Refuses<std::invalid_argument>([&] { Peer::Create({"registry", "a", path, {}}, {"a"}); });
  Refuses<std::invalid_argument>([&] { Peer::Create({kEdit, "a", path, update}, {"a"}); });
  Refuses<std::invalid_argument>([&] { Peer::Create({"registry", "a", path.string() + kEdit, update}, {"a"}); });
  assert(!std::filesystem::exists(path));

  {
    auto a = Peer::Create(options, {"a"}, 10);
    Refuses<std::runtime_error>([&] { Peer::Reopen(options); });
    Refuses<std::invalid_argument>([&] { a.Tick(9); });
    Refuses<Peer::NotLeader>([&] { (void)a.Propose(0, kEdit, 10); });

    const auto now = a.GetStatus().deadline_ms;
    std::thread other([&] {
      Refuses<std::logic_error>([&] { a.Tick(now); });
      Refuses<std::logic_error>([&] { (void)a.Progress(); });
      Refuses<std::logic_error>([&] { (void)a.GetDiagnostics(); });
      Refuses<std::logic_error>([&] { (void)a.TakeRequests(); });
      Refuses<std::logic_error>([&] { (void)a.GetStatus(); });
    });
    other.join();

    a.Tick(now);
    const auto status = a.GetStatus();
    assert(status.leader_ready && status.committed == 1 && status.applied == 1);
    Refuses<Peer::NotLeader>([&] { (void)a.Propose(status.term - 1, kEdit, now); });

    assert(a.Propose(status.term, {}, now).index == 2 && sign.empty());
    const auto edit = a.Propose(status.term, kEdit, now);
    assert(edit.index == 3 && edit.term == status.term && sign == kEdit);
    assert(a.TakeRequests().empty());
    a.Snapshot(sign, now);
  }

  sign.clear();
  Refuses<std::runtime_error>([&] { Peer::Create(options, {"a"}); });
  Refuses<std::runtime_error>([&] { Peer::Reopen({"other", "a", path, update, Sign(update), "sign/1"}); });
  Refuses<std::runtime_error>([&] { Peer::Reopen({"registry", "a", path, update}); });
  Refuses<std::runtime_error>([&] { Peer::Reopen({"registry", "a", path, update, Sign(update), "sign/2"}); });

  struct BrokenImage {};
  Refuses<BrokenImage>([&] {
    Peer::Reopen({"registry", "a", path, update, [](AppliedData) -> Peer::Activate { throw BrokenImage{}; }, "sign/1"});
  });
  assert(sign.empty());

  auto recovered = Peer::Reopen(options);
  assert(recovered.GetStatus().applied == 3 && sign == kEdit);
  assert(recovered.Progress().last_update.value().index == 3);
  const auto loaded = recovered.GetDiagnostics();
  assert(!loaded.stopped && !loaded.needs_drain && loaded.image_step == Peer::ImageStep::kIdle);
  assert(loaded.log.value().snapshot.value().index == 3 && loaded.log->first_index == 4);
  assert(loaded.last_restore.value().index == 3 && loaded.last_update.value().index == 3);
}

Peer::Request ToB(Peer& a, uint64_t now) {
  auto calls = a.TakeRequests();
  assert(calls.size() == 2 && calls[0].destination == "b" && calls[1].destination == "c");
  assert(calls[0].ticket.Number() != calls[1].ticket.Number());
  assert(a.TakeRequests().empty());

  a.Complete(calls[1].ticket, "c", {}, now);
  return std::move(calls[0]);
}

void Three(const std::filesystem::path& path) {
  auto ignore = [](AppliedData) {};
  std::optional<Peer::CommitPosition> correction;
  Peer::Options leader{"registry", "a", path / "a", [&](AppliedData entry) {
                         assert(entry.data == kEdit);
                         correction = Peer::CommitPosition{"registry", entry.position};
                       }};
  Peer::Options follower{"registry", "b", path / "b", ignore};
  const std::vector<std::string> voters{"a", "b", "c"};

  auto old = [&] {
    auto a = Peer::Create(leader, voters, 0);
    const auto now = a.GetStatus().deadline_ms;
    a.Tick(now);
    return ToB(a, now);
  }();

  auto a = Peer::Reopen(leader, 0);
  const auto now = a.GetStatus().deadline_ms;
  a.Tick(now);

  {
    auto b = Peer::Create(follower, voters, 0);
    const auto late = b.Receive("a", old.data, now);
    Refuses<std::invalid_argument>([&] { a.Complete(old.ticket, "b", late, now); });

    auto exchange = [&] {
      auto call = ToB(a, now);
      if (a.GetStatus().term == 0) {
        assert(call.ticket.Number() == old.ticket.Number());
      }

      Refuses<std::invalid_argument>([&] { (void)b.Receive("c", call.data, now); });
      Refuses<std::invalid_argument>([&] { (void)b.Receive(std::string("a\0x", 3), call.data, now); });

      auto reply = b.Receive("a", call.data, now);
      b.Tick(now);
      Refuses<std::invalid_argument>([&] { a.Complete(call.ticket, "c", reply, now); });
      a.Complete(call.ticket, "b", reply, now);
      a.Complete(call.ticket, "b", reply, now);
    };

    exchange();  // Pre-vote.
    exchange();  // Vote.
    exchange();  // Opening entry.
    const auto edit = a.Propose(a.GetStatus().term, kEdit, now);
    assert(!correction);
    exchange();
    assert(a.GetStatus().applied == edit.index && b.GetStatus().applied < edit.index);
    assert(correction && a.HasApplied(*correction) && !b.HasApplied(*correction));
    Refuses<std::invalid_argument>([&] { (void)a.HasApplied({"fees", correction->position}); });
  }

  const auto next = a.GetStatus().deadline_ms;
  a.Tick(next);
  auto commit = ToB(a, next);
  struct BrokenSign {};
  follower.apply = [&](AppliedData entry) {
    assert(entry.data == kEdit && entry.position.index == a.GetStatus().applied);
    throw BrokenSign{};
  };

  auto b = Peer::Reopen(follower, now);
  Refuses<BrokenSign>([&] { (void)b.Receive("a", commit.data, next); });
  assert(b.Progress().group == "registry" && !b.Progress().last_update);
  Refuses<Peer::Stopped>([&] { (void)b.HasApplied(*correction); });
  Refuses<Peer::Stopped>([&] { (void)b.TakeRequests(); });
  Refuses<Peer::Stopped>([&] { b.Tick(next); });

  std::string sign;
  follower.apply = [&](AppliedData entry) { sign = std::move(entry.data); };
  auto recovered = Peer::Reopen(follower, now);
  auto answer = recovered.Receive("a", commit.data, next);
  assert(recovered.HasApplied(*correction));
  assert(sign == kEdit && !answer.empty());
}

// A and B run on the same test clock. Deliver one exchange at a time
// so we can ask who votes between the two entries in Raft §6.
void Exchange(Peer& from, Peer& to, uint64_t now, const std::string& sender = "a") {
  const auto calls = from.TakeRequests();
  const auto target = sender == "a" ? "b" : "a";
  assert(calls.size() == 1 && calls.front().destination == target);

  const auto& call = calls.front();
  from.Complete(call.ticket, target, to.Receive(sender, call.data, now), now);
}

void Payments(const std::filesystem::path& path) {
  using Outcome = Peer::Write::Outcome;
  unsigned total = 0;
  std::map<std::string, unsigned> saved;
  std::map<uint64_t, unsigned> replies;
  auto apply = [&](AppliedData entry) {
    // A request ID buys one appointment for $3. A second log entry for
    // that ID returns the original total even after another payment.
    if (!saved.contains(entry.data)) {
      total += 3;
      saved.emplace(entry.data, total);
    }

    replies.emplace(entry.position.index, saved.at(entry.data));
  };

  auto a = Peer::Create({"fees", "a", path / "a", apply}, {"a", "b"}, 0);
  auto b = Peer::Create({"fees", "b", path / "b", [](AppliedData) {}}, {"a", "b"}, 0);
  const auto now = a.GetStatus().deadline_ms;
  a.Tick(now);
  for (int i = 0; i < 3; ++i) {
    Exchange(a, b, now);
  }

  const auto term = a.GetStatus().term;
  const auto deadline = now + 10;
  auto lookup = [&](LogPosition position) { return replies.at(position.index); };
  const auto early = a.QueueWrite(term, "41", deadline);
  std::thread caller([early] { assert(early.Cancel() == Outcome::kCancelled); });
  caller.join();
  Refuses<Peer::Cancelled>([&] { (void)a.StartWrite(early, now); });

  const auto lost = a.QueueWrite(term, "41", deadline);
  assert(a.StartWrite(lost, now).index == 2);
  assert(!a.CheckWrite(lost, lookup, now));
  assert(lost.Cancel() == Outcome::kUnknown);
  Exchange(a, b, now);
  assert(total == 3);
  Refuses<Peer::OutcomeUnknown>([&] { (void)a.CheckWrite(lost, lookup, now); });

  const auto next = a.QueueWrite(term, "42", deadline);
  assert(a.StartWrite(next, now).index == 3);
  Exchange(a, b, now);
  assert(total == 6);
  Refuses<Peer::OutcomeUnknown>([&] { (void)a.CheckWrite(next, lookup, deadline); });

  const auto retry = a.QueueWrite(term, "41", deadline + 10);
  const auto proposal = a.StartWrite(retry, deadline);
  Refuses<std::invalid_argument>([&] { (void)b.CheckWrite(retry, lookup, deadline); });
  Exchange(a, b, deadline);
  const auto reply = a.CheckWrite(retry, lookup, deadline).value();
  assert(reply.commit.group == "fees" && reply.commit.position.term == term);
  assert(reply.commit.position.index == proposal.index && proposal.index == 4);
  assert(reply.result == 3 && total == 6);
  assert(retry.Cancel() == Outcome::kApplied);
}

// A loses contact with B and C after saving Alice's proposal. B's
// opening entry replaces it. The applied index alone would let A
// report success for an appointment that never reached the book.
void ReplacedWrite(const std::filesystem::path& path) {
  const std::vector<std::string> voters{"a", "b", "c"};
  auto unexpected = [](AppliedData) { assert(false); };
  auto a = Peer::Create({"fees", "a", path / "a", unexpected}, voters, 0);
  auto b = Peer::Create({"fees", "b", path / "b", unexpected}, voters, 0);
  auto c = Peer::Create({"fees", "c", path / "c", unexpected}, voters, 0);

  auto now = a.GetStatus().deadline_ms;
  a.Tick(now);
  for (int round = 0; round < 3; ++round) {
    for (const auto& call : a.TakeRequests()) {
      auto& target = call.destination == "b" ? b : c;
      a.Complete(call.ticket, call.destination, target.Receive("a", call.data, now), now);
    }
  }

  const auto payment = a.QueueWrite(a.GetStatus().term, "41", now + 10000);
  const auto proposal = a.StartWrite(payment, now);
  assert(proposal.index == 2 && a.GetStatus().applied == 1);
  const auto lost = a.TakeRequests();
  assert(lost.size() == 2);

  // Keep A offline through B's election. Drop its share of the calls
  // so B can try again after the next heartbeat.
  now = std::max(b.GetStatus().deadline_ms, c.GetStatus().deadline_ms);
  b.Tick(now);
  for (int round = 0; round < 3; ++round) {
    for (const auto& call : b.TakeRequests()) {
      const auto reply = call.destination == "c" ? c.Receive("b", call.data, now) : std::string{};
      b.Complete(call.ticket, call.destination, reply, now);
    }
  }
  assert(b.GetStatus().leader_ready && b.GetStatus().term > proposal.term);

  now = b.GetStatus().deadline_ms;
  b.Tick(now);
  for (const auto& call : b.TakeRequests()) {
    auto& target = call.destination == "a" ? a : c;
    b.Complete(call.ticket, call.destination, target.Receive("b", call.data, now), now);
  }
  assert(a.GetStatus().applied == proposal.index && a.GetStatus().term > proposal.term);
  auto lookup = [](LogPosition) { return 3; };
  Refuses<Peer::OutcomeUnknown>([&] { (void)a.CheckWrite(payment, lookup, now); });
  assert(payment.Cancel() == Peer::Write::Outcome::kUnknown);
}

void Handoff(const std::filesystem::path& path) {
  auto ignore = [](AppliedData) {};
  auto a = Peer::Create({"fees", "a", path / "a", ignore}, {"a", "b"}, 0);
  auto b = Peer::Create({"fees", "b", path / "b", ignore}, {"a", "b"}, 0);
  auto now = a.GetStatus().deadline_ms;
  assert(!a.GetStatus().known_leader);

  a.Tick(now);
  for (int i = 0; i < 3; ++i) {
    Exchange(a, b, now);
  }

  const auto first = a.GetStatus();
  assert(first.leader_ready && first.known_leader == "a");
  Refuses<Peer::NotLeader>([&] { a.TransferTo(first.term - 1, "b", now); });
  Refuses<std::invalid_argument>([&] { a.TransferTo(first.term, "a", now); });
  Refuses<std::invalid_argument>([&] { a.TransferTo(first.term, kEdit, now); });

  // Lose the request to campaign. Keep the heartbeats flowing. The
  // transfer flag clears on timeout even though A is still the leader.
  a.TransferTo(first.term, "b", now);
  const auto lost = a.TakeRequests();
  assert(lost.size() == 1 && lost.front().destination == "b");
  a.Complete(lost.front().ticket, "b", {}, now);
  assert(a.GetStatus().transferring);

  for (int round = 0; round < 20 && a.GetStatus().transferring; ++round) {
    now = a.GetStatus().deadline_ms;
    a.Tick(now);
    Exchange(a, b, now);
  }

  const auto still = a.GetStatus();
  assert(!still.transferring && still.leader_ready);
  assert(still.term == first.term && still.known_leader == "a");

  // The old leader sends one request. Its successor asks for a vote
  // and then sends its opening entry back in the other direction.
  auto handoff = [&](Peer& from, Peer& to, const std::string& sender, const std::string& target) {
    const auto term = from.GetStatus().term;
    const auto waiting = from.QueueWrite(term, kEdit, now + 1000);
    from.TransferTo(term, target, now);
    assert(from.GetStatus().transferring);
    Refuses<Peer::Busy>([&] { (void)from.Propose(term, kEdit, now); });

    // A transfer can start while a write waits in the host queue. The
    // driver refuses the proposal before assigning it a position.
    Refuses<Peer::Busy>([&] { (void)from.StartWrite(waiting, now); });
    assert(waiting.Cancel() == Peer::Write::Outcome::kCancelled);

    Exchange(from, to, now, sender);
    Exchange(to, from, now, target);
    Exchange(to, from, now, target);

    const auto status = from.GetStatus();
    assert(!status.transferring && status.known_leader == target);
    assert(status.term > term && to.GetStatus().leader_ready);
  };

  // A comes back as leader. A command queued in its first term has
  // lost its authority. Neither refusal may consume a log index.
  const auto old = a.QueueWrite(first.term, kEdit, now + 1000);
  handoff(a, b, "a", "b");
  handoff(b, a, "b", "a");
  Refuses<Peer::NotLeader>([&] { (void)a.StartWrite(old, now); });
  assert(old.Cancel() == Peer::Write::Outcome::kCancelled);
  Refuses<Peer::NotLeader>([&] { (void)a.Propose(first.term, kEdit, now); });
  assert(a.Propose(a.GetStatus().term, kEdit, now).index == 4);
}

quorumkit::raft::MembershipView Resize(const std::filesystem::path& path) {
  const std::vector<std::string> one{"a"}, pair{"a", "b"};
  auto ignore = [](AppliedData) {};
  auto a = Peer::Create({"registry", "a", path / "a", ignore, Sign(ignore), "sign/1"}, one, 0);
  auto b = Peer::JoinAsLearner({"registry", "b", path / "b", ignore}, 0);
  auto now = a.GetStatus().deadline_ms;
  a.Tick(now);
  const auto term = a.GetStatus().term;

  const auto first = a.ReadMembership(term, now);
  Refuses<std::invalid_argument>([&] { (void)b.CheckMembership(first); });
  const auto start = a.CheckMembership(first).value();
  assert(start.group == "registry" && start.term == term && start.voters.peers == one);
  Refuses<std::invalid_argument>([&] { (void)a.AddVoter(kEdit, start, now); });
  Refuses<std::invalid_argument>([&] { (void)a.RemoveVoter("a", start, now); });

  const auto add = a.AddVoter("b", start, now);
  Refuses<Peer::Busy>([&] { (void)a.AddVoter("c", start, now); });
  Refuses<Peer::Busy>([&] { (void)a.BeginRead(term, now); });
  const auto catchup = a.CheckMembership(a.ReadMembership(term, now)).value();
  assert(catchup.voters.peers == one && catchup.target == pair);
  Refuses<Peer::StaleMembership>([&] { (void)a.CheckMembership(first); });
  Refuses<Peer::StaleMembership>([&] { (void)a.AddVoter("c", catchup, now); });
  Exchange(a, b, now);

  now += 100;
  a.Tick(now);
  Exchange(a, b, now);
  assert(!a.CheckChange(add));

  // A has written the joint entry. A quorum read appends a barrier.
  const auto read = a.ReadMembership(term, now);
  assert(!a.CheckMembership(read));
  Exchange(a, b, now);
  const auto joint = a.CheckMembership(read).value();
  assert(joint.configuration_index == 2 && joint.applied == 3);
  assert(joint.voters.peers == pair && joint.voters.old_peers == one && joint.target == pair);
  assert(!a.CheckChange(add));
  Refuses<Peer::StaleMembership>([&] { (void)a.RemoveVoter("b", joint, now); });

  const auto finish = a.ReadMembership(term, now);
  Exchange(a, b, now);
  auto current = a.CheckMembership(finish).value();
  assert(current.configuration_index == 4 && current.applied == 5);
  assert(current.voters.peers == pair && current.voters.old_peers.empty() && !current.target);
  assert(start.voters.peers == one && !start.target);

  // A needs a new reply from B even though both just confirmed the list.
  const auto query = a.BeginRead(term, now);
  assert(!a.CheckRead(query));
  Refuses<std::invalid_argument>([&] { (void)b.CheckRead(query); });
  Exchange(a, b, now);
  assert(a.CheckRead(query));
  assert(a.GetStatus().applied == current.applied);
  Refuses<std::invalid_argument>([&] { (void)a.CheckRead(query); });

  // A snapshot moves the guard. The reply still names the final entry.
  a.Snapshot({}, now);
  const auto added = a.CheckChange(add).value();
  assert(added.group == "registry" && added.position.term == term && added.position.index == 4);
  assert(a.HasApplied(added) && b.HasApplied(added));
  Refuses<Peer::StaleMembership>([&] { (void)a.RemoveVoter("b", current, now); });
  const auto after = a.ReadMembership(term, now);
  Exchange(a, b, now);
  current = a.CheckMembership(after).value();
  assert(current.configuration_index == 5);

  const auto remove = a.RemoveVoter("b", current, now);
  assert(!a.CheckChange(remove));
  Exchange(a, b, now);
  assert(a.CheckChange(remove)->position.index == 7);
  Refuses<Peer::OutcomeUnknown>([&] { (void)a.CheckChange(add); });
  Refuses<Peer::StaleMembership>([&] { (void)a.AddVoter("b", start, now); });
  assert(a.TakeRequests().empty());
  assert(a.Propose(term, kEdit, now).index == 8 && a.GetStatus().applied == 8);

  Refuses<Peer::StaleMembership>([&] { Peer::Retire("b", path / "b", joint); });
  return a.CheckMembership(a.ReadMembership(term, now)).value();
}

void Retire(const std::filesystem::path& path) {
  const auto final = Resize(path);
  assert(final.configuration_index == 7 && final.applied == 8);
  Refuses<Peer::StaleMembership>([&] { Peer::Retire("a", path / "a", final); });
  Refuses<std::invalid_argument>([&] { Peer::Retire("b", path.string() + kEdit, final); });
  Refuses<std::runtime_error>([&] { Peer::Retire("b", path / "a", final); });

  // Keep A running. Closing B releases its lock for the operator.
  const auto ignore = [](AppliedData) {};
  auto a = Peer::Reopen({"registry", "a", path / "a", ignore, Sign(ignore), "sign/1"});
  Peer::Retire("b", path / "b", final);
  Refuses<std::runtime_error>([&] { Peer::Reopen({"registry", "b", path / "b", ignore}); });
  a.Tick(a.GetStatus().deadline_ms);
  assert(a.GetStatus().leader_ready);
}

// A lost the reply and closed. The transport still owns the packet.
// Can another group use the same transfer slot?
void LastPacket(const std::filesystem::path& path) {
  const quorumkit::raft::TransferPool pool({1, 272 << 20, 3, 500, true});
  auto ignore = [](AppliedData) {};
  const auto prepare = [&](Peer& a, const std::string& group) {
    a.ShareSnapshotTransfers(pool);
    a.Tick(2000);
    const auto term = a.GetStatus().term;
    assert(a.Propose(term, kEdit, 2000).index == 2);
    a.Snapshot(kEdit, 2000);
    assert(a.Propose(term, "Shirley", 2000).index == 3);

    auto b = Peer::JoinAsLearner({group, "b", path / group / "b", ignore, Sign(ignore), "sign/1"}, 2000);
    const auto members = a.CheckMembership(a.ReadMembership(term, 2000)).value();
    (void)a.AddVoter("b", members, 2000);
    Exchange(a, b, 2000);
  };

  // Make an extra packet copy and drop the original request and voter.
  // The ticket has finished. The extra copy still owns the reservation.
  auto saved = [&] {
    auto a = Peer::Create({"north", "a", path / "north/a", ignore, Sign(ignore), "sign/1"}, {"a"}, 0);
    prepare(a, "north");
    a.Tick(2100);
    auto calls = a.TakeRequests();
    assert(calls.size() == 1 && a.GetSnapshotTransfers().encoded == 1);
    a.Complete(calls.front().ticket, "b", {}, 2100);
    return calls;
  }();
  auto copy = saved;
  saved.clear();

  auto other = Peer::Create({"south", "a", path / "south/a", ignore, Sign(ignore), "sign/1"}, {"a"}, 0);
  prepare(other, "south");
  other.Tick(2100);
  assert(other.TakeRequests().empty() && !other.GetSnapshotTransfers().encoded);
  const auto busy = pool.Read().value();
  assert(busy.jobs == 1 && busy.waiting == 1 && busy.peak_jobs == 1);
  // The five-byte district name and two single-byte peers add 28
  // route bytes. Charge the image and all three packet copies once.
  assert(busy.bytes == 4 * copy.front().data.size() - 28 && busy.peak_bytes == busy.bytes);
  std::thread sender([calls = std::move(copy)] { assert(!calls.front().data.empty()); });
  sender.join();
  const auto next = pool.Read().value();
  assert(!next.jobs && !next.bytes && next.waiting == 1 && next.peak_bytes == busy.peak_bytes);
  other.Tick(2200);
  assert(other.GetSnapshotTransfers().encoded == 1);

  // South stops before the transport takes its packet. Keep the stopped
  // object for diagnostics. It must give back the unused slot now.
  const auto image = path / "south/a/quorumkit/image";
  std::filesystem::rename(image, path / "previous");
  assert(std::filesystem::create_directory(image));
  Refuses<Peer::Stopped>([&] { other.Snapshot("Shirley", 2200); });
  Refuses<Peer::Stopped>([&] { (void)other.TakeRequests(); });
  const auto idle = pool.Read().value();
  assert(!idle.jobs && !idle.bytes && !idle.waiting && idle.peak_bytes == busy.bytes);

  auto east = Peer::Create({"east", "a", path / "east/a", ignore, Sign(ignore), "sign/1"}, {"a"}, 0);
  prepare(east, "east");
  east.Tick(2300);
  assert(east.TakeRequests().size() == 1 && east.GetSnapshotTransfers().encoded == 1);
  assert(other.GetDiagnostics().stopped);
}

// B installed the image. Its next request needs the first entry above it.
void ReplayGrace(const std::filesystem::path& path) {
  using Pool = quorumkit::raft::SnapshotPool;
  auto ignore = [](AppliedData) {};
  auto a = Peer::Create({"registry", "a", path / "a", ignore, Sign(ignore), "sign/1"}, {"a"}, 0);
  auto now = a.GetStatus().deadline_ms;
  a.Tick(now);
  const auto term = a.GetStatus().term;
  using Transfers = quorumkit::raft::TransferPool;
  Refuses<std::invalid_argument>([] { Transfers pool({1, 68 << 20, 2, 500, true}); });
  {
    const Transfers pool({1, 204 << 20, 2, 500, true});
    a.ShareSnapshotTransfers(pool);
    Refuses<std::invalid_argument>([&] { a.ShareSnapshotTransfers(pool); });
    Refuses<std::invalid_argument>([&] { a.ShareSnapshotInstalls(pool); });
  }

  Refuses<std::invalid_argument>([&] { a.PaceSnapshotTransfers({4096, 4096}); });
  a.PaceSnapshotTransfers({4096, 68 << 20});
  Refuses<std::invalid_argument>([&] { a.PaceSnapshotTransfers({8192, 68 << 20}); });
  assert(a.Propose(term, "Dave", now).index == 2);
  a.Snapshot("Dave", now);
  const auto edit = a.Propose(term, "Steve", now);

  auto b = Peer::JoinAsLearner({"registry", "b", path / "b", ignore, Sign(ignore), "sign/1"}, now);
  b.ShareSnapshotInstalls(Transfers({1, 204 << 20, 2, 500, true}));
  const auto membership = a.CheckMembership(a.ReadMembership(term, now)).value();
  const auto add = a.AddVoter("b", membership, now);
  Exchange(a, b, now);
  now += 100;
  a.Tick(now);
  Exchange(a, b, now);
  assert(b.GetInstallations().activated == 1 && !a.CheckChange(add));
  const auto sent = a.GetSnapshotTransfers();
  assert(sent.encoded == 1 && sent.replies == 1 && !sent.outstanding);
  assert(sent.latest.value().index == 2 && sent.peak_request_bytes == sent.request_bytes);
  assert(!sent.retries && !sent.retry_bytes && !sent.paced && !sent.no_reply && !sent.saturated);
  assert(!b.GetSnapshotTransfers().latest);

  const Pool pool({1, 1 << 20, 1 << 20, 4096});
  Pool::Request request{
      {.max_log_entries = 1}, quorumkit::raft::SnapshotCheck::kRoutine, 8, 256, 4096, 4096, now + 500, 1 << 20};
  request.grace = {250, 4096};
  const auto wait = std::get<Pool::Skipped>(pool.Reserve(a, request, now));
  assert(wait.reason == Pool::Reason::kReplay && wait.retry_ms == now + 250);
  now += 100;
  a.Tick(now);
  Exchange(a, b, now);
  assert(b.GetDiagnostics().last_update->index == edit.index);
  assert(std::holds_alternative<Pool::Ticket>(pool.Reserve(a, request, now)));
}

// Restart B with a fresh application after it installs A's snapshot.
// Try removing A with and without B's last reply.
void RemoveLeader(const std::filesystem::path& path, bool lose_reply) {
  auto ignore = [](AppliedData) {};
  std::string sign;
  auto update = [&](AppliedData entry) { sign = std::move(entry.data); };
  Peer::Options learner{"registry", "b", path / "b", update, Sign(update), "sign/1"};
  auto a = Peer::Create({"registry", "a", path / "a", ignore, Sign(ignore), "sign/1"}, {"a"}, 0);
  auto now = a.GetStatus().deadline_ms;
  a.Tick(now);
  const auto term = a.GetStatus().term;
  assert(a.Propose(term, kEdit, now).index == 2);
  a.Snapshot(kEdit, now);

  const auto start = a.CheckMembership(a.ReadMembership(term, now)).value();
  auto add = a.AddVoter("b", start, now);
  {
    auto b = Peer::JoinAsLearner(learner, now);
    Exchange(a, b, now);
    now += 100;
    a.Tick(now);
    Exchange(a, b, now);
    assert(sign == kEdit && !a.CheckChange(add));
    const auto installed = b.GetDiagnostics();
    assert(installed.log.value().snapshot.value().index == 2 && installed.last_restore.value().index == 2);
    assert(!installed.image && !a.GetDiagnostics().last_restore);
    const auto live = b.GetInstallations();
    assert(live.offers == 1 && live.published == 1 && live.ready == 1 && live.activated == 1 && !live.reopened);
    assert(live.latest.value().term == term && live.latest->index == 2);
    assert(live.outcome == Peer::OfferOutcome::kReady && live.publication == Peer::Publication::kPublished);
    assert(live.edits.suffix == quorumkit::raft::InstallProgress::Suffix::kDiscard && live.edits.first_index == 1);
    assert(live.edits.through == quorumkit::raft::InstallProgress::Step::kLoadReturned);
  }

  sign.clear();
  auto b = Peer::Reopen(learner, now);
  assert(sign == kEdit);
  const auto loaded = b.GetInstallations();
  assert(loaded.reopened == 1 && !loaded.offers && !loaded.activated && !loaded.latest);
  for (int i = 0; i < 2; ++i) {
    now += 100;
    a.Tick(now);
    Exchange(a, b, now);
  }
  assert(a.CheckChange(add)->position.index == 4);

  auto read = a.ReadMembership(term, now);
  Exchange(a, b, now);
  const auto pair = a.CheckMembership(read).value();
  const auto remove = a.RemoveVoter("a", pair, now);
  Exchange(a, b, now);
  assert(!a.CheckChange(remove));

  read = a.ReadMembership(term, now);
  assert(!a.CheckMembership(read));
  if (lose_reply) {
    a.Tick(now + 100);
    a.Tick(now + 2000);
    Refuses<Peer::OutcomeUnknown>([&] { (void)a.CheckChange(remove); });
  } else {
    Exchange(a, b, now);
    const auto removed = a.CheckChange(remove).value();
    assert(removed.position.index == 6 && removed.position.term == term);
  }

  assert(!a.GetStatus().leader_ready);
  Refuses<Peer::StaleMembership>([&] { (void)a.CheckMembership(read); });
  Refuses<Peer::NotLeader>([&] { (void)a.RemoveVoter("a", pair, now + 2000); });
}

// Replay both fees in one event. Keep the original position of each
// successful callback even when an election has advanced the term.
void StopAboveCut(const std::filesystem::path& path) {
  struct BrokenBook {};
  int total = 0;
  int refuse = 0;
  auto charge = [&](AppliedData entry) {
    assert(entry.data.size() == 1);
    const int fee = entry.data.front();
    if (fee == refuse) throw BrokenBook{};
    total += fee;
  };
  Peer::Options book{"fees", "a", path, charge, Sign(charge), "fees/1"};

  LogPosition cut, first, second;
  {
    auto a = Peer::Create(book, {"a"}, 0);
    const auto now = a.GetStatus().deadline_ms;
    a.Tick(now);
    const auto term = a.GetStatus().term;
    cut = a.Propose(term, "\x07", now);
    a.Snapshot("\x07", now);
    first = a.Propose(term, "\x02", now);
    second = a.Propose(term, "\x01", now);
    assert(total == 10);
  }

  total = 0;
  refuse = 7;
  Refuses<BrokenBook>([&] { Peer::Reopen(book, 0); });
  assert(total == 0);
  for (const int fee : {2, 1}) {
    total = 0;
    refuse = fee;
    auto a = Peer::Reopen(book, 0);
    assert(total == 7);
    Refuses<BrokenBook>([&] { a.Tick(a.GetStatus().deadline_ms); });

    const auto stopped = a.GetDiagnostics();
    const auto expected = fee == 2 ? cut : first;
    assert(stopped.stopped && stopped.needs_drain && stopped.last_restore.value().index == cut.index);
    assert(stopped.last_update.value().term == expected.term && stopped.last_update->index == expected.index);
    assert(stopped.log.value().applied >= second.index && total == (fee == 2 ? 7 : 9));
    assert(a.GetInstallations().reopened == 1 && !a.GetInstallations().activated);
  }

  total = 0;
  refuse = 0;
  auto recovered = Peer::Reopen(book, 0);
  recovered.Tick(recovered.GetStatus().deadline_ms);
  assert(total == 10 && recovered.GetDiagnostics().last_update.value().index == second.index);
}

void FailedSave(const std::filesystem::path& path) {
  auto update = [](AppliedData) {};
  auto a = Peer::Create({"registry", "a", path, update, Sign(update), "sign/1"}, {"a"}, 0);
  const auto now = a.GetStatus().deadline_ms;
  a.Tick(now);
  const auto edit = a.Propose(a.GetStatus().term, kEdit, now);
  assert(edit.index == 2);

  const auto queued = a.QueueWrite(edit.term, "Shirley", now + 1000);
  assert(std::filesystem::create_directory(path / "quorumkit" / "image"));
  Refuses<Peer::Stopped>([&] { a.Snapshot(kEdit, now); });
  Refuses<Peer::Stopped>([&] { (void)a.StartWrite(queued, now); });
  assert(queued.Cancel() == Peer::Write::Outcome::kCancelled);

  const auto progress = a.Progress();
  assert(progress.group == "registry" && progress.last_update);
  assert(progress.last_update->term == edit.term && progress.last_update->index == edit.index);
  const auto failed = a.GetDiagnostics();
  assert(failed.stopped && !failed.log.value().snapshot && failed.log->tip.value().index == edit.index);
  assert(failed.last_update.value().index == edit.index && !failed.last_restore);
  const auto batch = a.TakeSnapshotSaves();
  assert(batch.records.size() == 1 && !batch.dropped && a.TakeSnapshotSaves().records.empty());
  assert(batch.records.at(0).result == Peer::SaveResult::kUnchanged);
  const auto saved = a.LatestSnapshotSave().value();
  assert(saved.cut.value().index == edit.index && saved.result == Peer::SaveResult::kUnchanged);
  assert(!a.GetSnapshotTransfers().latest);
  Refuses<Peer::Stopped>([&] { (void)a.GetStatus(); });
  Refuses<Peer::Stopped>([&] { (void)a.TakeRequests(); });
}

void Reentry(const std::filesystem::path& path) {
  std::function<void()> nested;
  auto a = Peer::Create({"registry", "a", path, [&](AppliedData) { nested(); }}, {"a"}, 0);
  const auto now = a.GetStatus().deadline_ms;
  a.Tick(now);

  nested = [&] {
    Refuses<std::logic_error>([&] { (void)a.TakeRequests(); });
    Refuses<std::logic_error>([&] { a.Tick(now); });
    Refuses<std::logic_error>([&] { (void)a.GetStatus(); });
    Refuses<std::logic_error>([&] { (void)a.ReadMembership(1, now); });
    Refuses<std::logic_error>([&] { (void)a.Progress(); });
    Refuses<std::logic_error>([&] { (void)a.GetDiagnostics(); });
    Refuses<std::logic_error>([&] { (void)a.TakeSnapshotSaves(); });
  };
  assert(a.Propose(a.GetStatus().term, kEdit, now).index == 2);
  Refuses<std::logic_error>([&] { a.Snapshot(kEdit, now); });
  assert(a.GetStatus().applied == 2);

  // The exception still belongs to the application. Only the first
  // callback returned, even though both proposals committed.
  struct BrokenSign {};
  nested = [] { throw BrokenSign{}; };
  const auto term = a.GetStatus().term;
  const auto admitted = a.QueueWrite(term, "Shirley", now + 1000);
  Refuses<BrokenSign>([&] { (void)a.StartWrite(admitted, now); });
  assert(admitted.Cancel() == Peer::Write::Outcome::kUnknown);

  const auto progress = a.Progress();
  assert(progress.group == "registry" && progress.last_update);
  assert(progress.last_update->index == 2 && progress.last_update->term == term);
  const auto stopped = a.GetDiagnostics();
  assert(stopped.stopped && stopped.needs_drain && stopped.log.value().applied == 3);
  assert(stopped.last_update.value().index == 2 && !stopped.image);
}

}  // namespace

int main() {
  char directory[] = "/tmp/qk-cpp-peer.XXXXXX";
  assert(mkdtemp(directory));
  const std::filesystem::path root(directory);

  SnapshotSizes(root / "sizes");
  FreezeBook(root / "capture");
  LastPacket(root / "transfer");
  ReplayGrace(root / "grace");
  One(root / "one");
  Three(root / "three");
  Payments(root / "payments");
  ReplacedWrite(root / "replaced");
  Handoff(root / "handoff");
  Retire(root / "resize");
  RemoveLeader(root / "remove", false);
  RemoveLeader(root / "lost", true);
  StopAboveCut(root / "fees");
  FailedSave(root / "fault");
  Reentry(root / "reentry");
  std::filesystem::remove_all(root);
}
