#include <cassert>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <typeinfo>
#include <vector>

#include "quorumkit/swim.hpp"

namespace {

namespace swim = quorumkit::swim;
using swim::Detector;
using swim::Health;
using swim::Report;

static_assert(!std::is_copy_constructible_v<Detector> && !std::is_move_constructible_v<Detector>);
static_assert(!std::is_copy_assignable_v<Detector> && !std::is_move_assignable_v<Detector>);

constexpr swim::Options kOptions{1, 7, 3, 10, 20, 3, 2};
constexpr Report kPeers[] = {{0, 0, Health::kAlive}, {3, 0, Health::kAlive}};

template <typename Exception, typename Call>
void Refuses(Call call) {
  try {
    call();
  } catch (const Exception& error) {
    assert(typeid(error) == typeid(Exception));
    return;
  }

  assert(false);
}

// Which reply did A count? Give B node number zero. Close B before
// delivery and keep C's direct reply in the queue until the next probe.
void LateReply() {
  Detector a(kOptions, kPeers, 0);
  const Report peers[] = {{1, 0, Health::kAlive}, kPeers[0]};
  Detector c({3, 8, 3, 10, 20, 3, 2}, peers, 0);

  swim::Node helpers[] = {0};
  const auto ping = a.Probe(10, 3, helpers);
  helpers[0] = 3;

  const auto direct = c.Receive(11, 1, ping.outgoing.at(0).bytes);
  const auto& timer = ping.timers.at(0);
  assert(timer.kind() == swim::TimerKind::kAsk && timer.due() == 13);
  assert(timer.observer() == 1 && timer.subject() == 3 && timer.boot() == 7 && timer.sequence() == 1);

  swim::Step relay;
  {
    const Report neighbors[] = {peers[0], kPeers[1]};
    Detector b({0, 9, 3, 10, 20, 3, 2}, neighbors, 0);

    const auto ask = a.Timeout(13, timer);
    assert(ask.outgoing.at(0).to == 0);
    assert(ask.timers.at(0).kind() == swim::TimerKind::kDeadline && ask.timers.at(0).due() == 20);

    const auto retry = b.Receive(14, 1, ask.outgoing.at(0).bytes);
    assert(retry.outgoing.at(0).to == 3);

    const auto ack = c.Receive(15, 0, retry.outgoing.at(0).bytes);
    assert(ack.outgoing.at(0).to == 0);

    relay = b.Receive(16, 3, ack.outgoing.at(0).bytes);
  }

  assert(relay.outgoing.at(0).to == 1);
  const auto first = a.Receive(17, 0, relay.outgoing.at(0).bytes);
  assert(first.outgoing.empty() && first.changes.empty() && first.timers.empty());

  const auto& result = first.result.value();
  assert(result.outcome == swim::Outcome::kRelayed && result.via == 0);
  assert(result.observer == 1 && result.subject == 3 && result.boot == 7 && result.sequence == 1);
  assert(result.incarnation == 0 && result.started == 10 && result.deadline == 20 && result.observed_at == 17);

  const auto second = a.Probe(20, 3);
  const auto late = a.Receive(21, 3, direct.outgoing.at(0).bytes);
  assert(!late.result && late.timers.at(0).sequence() == 2);
  assert(!a.Timeout(31, timer).result);

  const auto missed = a.Timeout(36, second.timers.at(0));
  assert(missed.result.value().outcome == swim::Outcome::kMissed && !missed.result->via);
  assert(missed.result->deadline == 30 && missed.result->observed_at == 36);

  const auto& alarm = missed.timers.at(0);
  assert(alarm.kind() == swim::TimerKind::kExpire && alarm.due() == 56 && alarm.subject() == 3);

  const auto third = a.Probe(40, 3);
  const auto reply = c.Receive(41, 1, third.outgoing.at(0).bytes);
  assert(reply.incarnation == 1);

  const auto& bytes = reply.outgoing.at(0).bytes;
  Refuses<std::invalid_argument>([&] { (void)a.Receive(99, 0, bytes); });
  Refuses<std::invalid_argument>([&] { (void)a.Receive(99, 3, std::span(bytes).first(bytes.size() - 1)); });

  const auto saved = a.LastStep();
  assert(saved.outgoing.at(0).bytes == third.outgoing.at(0).bytes && saved.timers.size() == 2);
  assert(saved.timers.at(0).due() == 43 && saved.timers.at(1).due() == 56);

  const auto back = a.Receive(42, 3, bytes);
  assert(back.result.value().outcome == swim::Outcome::kDirect && !back.result->via);
  assert(back.result->incarnation == 0 && back.result->sequence == 3 && back.timers.empty());

  const auto& view = back.changes.at(0);
  assert(view.observer() == 1 && view.observed_at() == 42);
  assert((view.report() == Report{3, 1, Health::kAlive}));
  assert(a.Timeout(56, alarm).changes.empty());

  auto departure = view.report();
  departure.state = Health::kLeft;
  const auto left = a.Notice(60, departure);
  assert(view.report().state == Health::kAlive);
  assert(left.changes.at(0).report().state == Health::kLeft);
  assert(a.Notice(61, view.report()).changes.empty());
  Refuses<std::invalid_argument>([&] { (void)a.Probe(70, 3); });
  assert(missed.changes.at(0).report().state == Health::kSuspect && result.sequence == 1);
}

// Hold both answers until the original observer and both senders close.
void RestartObserver() {
  const Report suspect{3, 0, Health::kSuspect};
  const swim::Node helpers[] = {0};
  swim::Step suspicion, ping, direct, ask, relay;
  {
    Detector a(kOptions, kPeers, 0);
    const Report old{1, 0, Health::kAlive};
    const Report atB[] = {old, kPeers[1]};
    const Report atC[] = {old, kPeers[0]};
    Detector b({0, 9, 3, 10, 20, 3, 2}, atB, 0);
    Detector c({3, 8, 3, 10, 20, 3, 2}, atC, 0);
    suspicion = a.Notice(0, suspect);
    ping = a.Probe(10, 3, helpers);
    direct = c.Receive(11, 1, ping.outgoing.at(0).bytes);
    ask = a.Timeout(13, ping.timers.at(0));
    const auto retry = b.Receive(14, 1, ask.outgoing.at(0).bytes);
    const auto ack = c.Receive(15, 0, retry.outgoing.at(0).bytes);
    relay = b.Receive(16, 3, ack.outgoing.at(0).bytes);
  }

  const Report discovered[] = {kPeers[0], suspect};
  Detector back({6, 17, 3, 10, 20, 3, 2}, discovered, 0);
  const auto current = back.Probe(10, 3, helpers);
  const auto early = back.Timeout(13, ping.timers.at(0));
  assert(early.outgoing.empty() && early.timers.at(0).kind() == swim::TimerKind::kAsk);
  const auto waiting = back.Timeout(13, current.timers.at(0));
  Refuses<std::invalid_argument>([&] { (void)back.Receive(17, 3, direct.outgoing.at(0).bytes); });
  Refuses<std::invalid_argument>([&] { (void)back.Receive(17, 0, relay.outgoing.at(0).bytes); });

  // The old deadline and alarm both match tick 20. Neither can spend
  // a timer owned by the new observer.
  for (const auto& old : {ask.timers.at(0), suspicion.timers.at(0)}) {
    assert(old.due() == 20);
    const auto late = back.Timeout(20, old);
    assert(!late.result && late.changes.empty() && late.timers.size() == 2);
    assert(late.timers.at(0).boot() == 17 && late.timers.at(1).observer() == 6);
  }
  assert(direct.incarnation == 1);
  const Report alive{3, direct.incarnation, Health::kAlive};
  assert(back.Notice(20, alive).changes.at(0).report() == alive);
  const auto miss = back.Timeout(20, waiting.timers.at(0));
  const auto& result = miss.result.value();
  assert(result.outcome == swim::Outcome::kMissed && result.observer == 6 && result.boot == 17);
  assert(result.sequence == 1 && !result.incarnation && miss.timers.empty() && miss.changes.empty());
}

// Can a failed call cancel a timer? Keep every timer from open.
void StartingAlarms() {
  std::vector<Report> rows;
  for (uint64_t i = 0; i < 512; ++i) {
    rows.push_back({i, UINT64_MAX - i, Health::kSuspect});
  }

  const swim::Options options{UINT64_MAX, UINT64_MAX, 3, 10, 20, 3, 2};
  Detector a(options, rows, 5);
  rows.push_back({512, 0, Health::kAlive});
  Refuses<std::invalid_argument>([&] { Detector b(options, rows, 5); });
  rows.clear();

  const auto start = a.LastStep();
  assert(start.incarnation == 0 && start.changes.size() == 512 && start.timers.size() == 512);
  assert(!start.result && start.outgoing.empty());

  const auto& first = start.timers.front();
  assert(first.incarnation() == UINT64_MAX && first.due() == 25);
  assert(start.changes.back().report().subject == 511 && start.changes.back().observed_at() == 5);

  Refuses<std::invalid_argument>([&] { (void)a.Timeout(4, first); });
  Refuses<std::invalid_argument>([&] { (void)a.Notice(5, {0, 1, static_cast<Health>(4)}); });
  Refuses<std::overflow_error>([&] { (void)a.Probe(UINT64_MAX - 9, 0); });
  assert(a.LastStep().changes.size() == 512);

  std::vector<swim::Node> helpers;
  for (uint64_t id = 1; id <= 17; ++id) {
    helpers.push_back(id);
  }

  Refuses<std::invalid_argument>([&] { (void)a.Probe(6, 0, helpers); });
  helpers.pop_back();

  const auto ping = a.Probe(6, 0, helpers);
  assert(ping.timers.size() == 513 && ping.timers.front().boot() == UINT64_MAX);

  const auto ask = a.Timeout(9, ping.timers.front());
  assert(ask.outgoing.size() == helpers.size());
  for (size_t i = 0; i < helpers.size(); ++i) {
    assert(ask.outgoing[i].to == helpers[i]);
    assert(ask.outgoing[i].bytes.size() == (i < 2 ? 72 : 55));
  }

  const auto miss = a.Timeout(16, ask.timers.at(0));
  assert(miss.result.value().incarnation == UINT64_MAX && miss.changes.empty());

  const auto expired = a.Timeout(25, first);
  assert(expired.timers.size() == 511);
  assert((expired.changes.at(0).report() == Report{0, UINT64_MAX, Health::kDead}));
}

// Deliver an ACK from a C handle after freeing the C++ ping.
void AnswerFromC() {
  Detector a(kOptions, kPeers, 0);
  const quorumkit_swim_options options{3, 8, 3, 10, 20, 3, 2};
  const quorumkit_swim_report peers[] = {{1, 0, QUORUMKIT_SWIM_ALIVE}, {0, 0, QUORUMKIT_SWIM_ALIVE}};
  quorumkit_swim* c = nullptr;
  quorumkit_swim_step step;
  assert(quorumkit_swim_open(&options, 0, peers, 2, &c, &step) == QUORUMKIT_SWIM_OK);

  {
    auto ping = a.Probe(10, 3);
    ping.outgoing.at(0).bytes.at(0) = 0;

    const auto saved = a.LastStep();
    const auto& packet = saved.outgoing.at(0).bytes;
    assert(packet.size() == 72 && packet.front() == 'S');
    assert(quorumkit_swim_receive(c, 11, 1, packet.data(), packet.size(), &step) == QUORUMKIT_SWIM_OK);
  }

  assert(step.packet_count == 1);
  const auto& ack = step.packets[0];
  const auto done = a.Receive(12, 3, {ack.data, ack.size});
  assert(quorumkit_swim_close(c) == QUORUMKIT_SWIM_OK);

  assert(done.result.value().outcome == swim::Outcome::kDirect && done.timers.empty());
}

void RefusedOpen() {
  const Report duplicate[] = {kPeers[0], kPeers[0]};
  Refuses<std::invalid_argument>([&] { Detector bad(kOptions, duplicate, 0); });

  const Report suspect[] = {{3, 7, Health::kSuspect}};
  Refuses<std::overflow_error>([&] { Detector bad(kOptions, suspect, UINT64_MAX); });
}

void OneThread() {
  Detector a(kOptions, kPeers, 0);
  std::thread other([&] {
    Refuses<std::logic_error>([&] { (void)a.LastStep(); });
    Refuses<std::logic_error>([&] { (void)a.Probe(10, 3); });
  });
  other.join();

  assert(a.Probe(0, 3).timers.at(0).sequence() == 1);
}

}  // namespace

int main() {
  LateReply();
  RestartObserver();
  StartingAlarms();
  AnswerFromC();
  RefusedOpen();
  OneThread();
}
