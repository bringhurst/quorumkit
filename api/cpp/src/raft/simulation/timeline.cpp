// Can two groups use the same peer names while one group loses a link?
// Give each group its own routes. Order all timers and packets together.
#include "quorumkit/raft/timeline.h"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

#include "../../instance.hpp"
#include "../../simulation/clock.hpp"
#include "delays.hpp"

namespace {

using Status = quorumkit_raft_sim_status;
using Link = std::pair<std::string, std::string>;

struct Channel {
  std::string name;
  quorumkit::raft::simulation::Delays delays;
  std::set<std::string> isolated;
  std::set<Link> cuts;
  std::map<Link, uint64_t> busy_until{};

  bool Blocked(const Link& link) const {
    return isolated.contains(link.first) || isolated.contains(link.second) || cuts.contains(link);
  }
};

struct Flight {
  uint64_t group;
  Link link;
};

bool Valid(const char* name) { return name && *name && std::char_traits<char>::length(name) <= 1024; }

}  // namespace

struct quorumkit_raft_timeline {
  explicit quorumkit_raft_timeline(uint64_t start) : events(start) {}

  const std::thread::id owner = std::this_thread::get_id();
  uint64_t last = 0;
  bool stopped = false;
  std::map<uint64_t, Channel> channels;

  // A timer has no route. Save an iterator so cancelling a superseded
  // election timeout never scans the other groups' packets.
  struct Event {
    uint64_t ticket;
    std::optional<Flight> packet;
  };
  using Clock = quorumkit::simulation::Clock<Event>;
  Clock events;
  std::map<uint64_t, Clock::Pending> pending;

  Status Enqueue(uint64_t due, std::optional<Flight> packet, uint64_t* ticket) {
    if (last == UINT64_MAX) throw std::overflow_error("Simulation tickets exhausted");

    auto event = events.Schedule(due, {++last, std::move(packet)});
    pending.emplace(last, event);
    *ticket = last;
    return QUORUMKIT_RAFT_SIM_OK;
  }

  bool Dropped(const Flight& packet) const {
    // Leaving and reopening a group with the same name must not route
    // the previous history's last packet to its replacement.
    auto channel = channels.find(packet.group);
    return channel == channels.end() || channel->second.Blocked(packet.link);
  }
};

namespace {

// Allocation can fail between the two queue inserts. Only destruction
// is safe then. A bad argument leaves the clock usable.
template <class Action>
Status Run(quorumkit_raft_timeline* clock, Action action) {
  if (!clock || clock->owner != std::this_thread::get_id()) return QUORUMKIT_RAFT_SIM_INVALID;
  if (clock->stopped) return QUORUMKIT_RAFT_SIM_STOPPED;

  try {
    return action();
  } catch (...) {
    clock->stopped = true;
    return QUORUMKIT_RAFT_SIM_STOPPED;
  }
}

template <class Action>
Status WithGroup(quorumkit_raft_timeline* clock, uint64_t group, Action action) {
  return Run(clock, [&] {
    auto channel = clock->channels.find(group);
    if (channel == clock->channels.end()) return QUORUMKIT_RAFT_SIM_INVALID;

    return action(channel->second);
  });
}

}  // namespace

Status quorumkit_raft_timeline_open(uint64_t start_ms, quorumkit_raft_timeline** out) {
  if (!out) return QUORUMKIT_RAFT_SIM_INVALID;

  try {
    *out = new quorumkit_raft_timeline(start_ms);
    return QUORUMKIT_RAFT_SIM_OK;
  } catch (...) {
    return QUORUMKIT_RAFT_SIM_STOPPED;
  }
}

void quorumkit_raft_timeline_close(quorumkit_raft_timeline* clock) { delete clock; }

Status quorumkit_raft_timeline_join(quorumkit_raft_timeline* clock, const char* name, uint64_t seed, uint64_t* group) {
  return Run(clock, [&] {
    if (!Valid(name) || !group) return QUORUMKIT_RAFT_SIM_INVALID;
    for (const auto& [id, channel] : clock->channels) {
      if (channel.name == name) return QUORUMKIT_RAFT_SIM_INVALID;
    }

    const auto id = quorumkit::NewInstance();
    clock->channels.emplace(id, Channel{name, quorumkit::raft::simulation::Delays(seed), {}, {}});
    *group = id;
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_timeline_leave(quorumkit_raft_timeline* clock, uint64_t group) {
  return Run(clock, [&] { return clock->channels.erase(group) ? QUORUMKIT_RAFT_SIM_OK : QUORUMKIT_RAFT_SIM_INVALID; });
}

Status quorumkit_raft_timeline_isolate(quorumkit_raft_timeline* clock, uint64_t group, const char* peer) {
  return WithGroup(clock, group, [&](Channel& channel) {
    if (!Valid(peer)) return QUORUMKIT_RAFT_SIM_INVALID;

    channel.isolated.emplace(peer);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_timeline_isolated(quorumkit_raft_timeline* clock, uint64_t group, const char* peer, bool* out) {
  return WithGroup(clock, group, [&](const Channel& channel) {
    if (!Valid(peer) || !out) return QUORUMKIT_RAFT_SIM_INVALID;

    *out = channel.isolated.contains(peer);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_timeline_cut(quorumkit_raft_timeline* clock, uint64_t group, const char* from, const char* to) {
  return WithGroup(clock, group, [&](Channel& channel) {
    if (!Valid(from) || !Valid(to)) return QUORUMKIT_RAFT_SIM_INVALID;

    channel.cuts.emplace(from, to);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_timeline_heal(quorumkit_raft_timeline* clock, uint64_t group) {
  return WithGroup(clock, group, [](Channel& channel) {
    channel.cuts.clear();
    channel.isolated.clear();
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_timeline_schedule(quorumkit_raft_timeline* clock, uint64_t at_ms, uint64_t* ticket) {
  return Run(clock, [&] {
    if (!ticket) return QUORUMKIT_RAFT_SIM_INVALID;

    return clock->Enqueue(at_ms, std::nullopt, ticket);
  });
}

Status quorumkit_raft_timeline_transmit(quorumkit_raft_timeline* clock, uint64_t group, const char* from,
                                        const char* to, uint64_t transmission_ms, uint64_t* ticket) {
  return WithGroup(clock, group, [&](Channel& channel) {
    if (!Valid(from) || !Valid(to) || !ticket) return QUORUMKIT_RAFT_SIM_INVALID;

    // A cut at send time consumes neither a ticket nor a delay. A cut
    // in flight can still suppress delivery at the chosen time.
    Flight packet{group, {from, to}};
    if (channel.Blocked(packet.link)) return QUORUMKIT_RAFT_SIM_EMPTY;
    const auto now = clock->events.Now();
    const auto last = channel.busy_until.find(packet.link);
    const auto start = last == channel.busy_until.end() ? now : std::max(now, last->second);
    if (start > UINT64_MAX - 14 || transmission_ms > UINT64_MAX - 14 - start) {
      return QUORUMKIT_RAFT_SIM_INVALID;
    }

    // The next packet can start as soon as this one leaves the wire.
    // Propagation can reorder arrivals. A canceled send still spent its
    // link time. Zero-cost schedules allocate no link state.
    const auto finish = start + transmission_ms;
    if (transmission_ms) {
      std::erase_if(channel.busy_until, [now](const auto& item) { return item.second <= now; });
      channel.busy_until.insert_or_assign(packet.link, finish);
    }
    return clock->Enqueue(finish + channel.delays.Next(), std::move(packet), ticket);
  });
}

Status quorumkit_raft_timeline_in_flight(quorumkit_raft_timeline* clock, uint64_t group, uint64_t* packets) {
  return WithGroup(clock, group, [&](const Channel&) {
    if (!packets) return QUORUMKIT_RAFT_SIM_INVALID;

    // Count the old packet until delivery decides whether to drop it.
    *packets = clock->events.Count([&](const auto& event) { return event.packet && event.packet->group == group; });
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_timeline_cancel(quorumkit_raft_timeline* clock, uint64_t ticket) {
  return Run(clock, [&] {
    auto item = clock->pending.find(ticket);
    if (item == clock->pending.end()) return QUORUMKIT_RAFT_SIM_EMPTY;

    clock->events.Cancel(item->second);
    clock->pending.erase(item);
    return QUORUMKIT_RAFT_SIM_OK;
  });
}

Status quorumkit_raft_timeline_next(quorumkit_raft_timeline* clock, uint64_t deadline_ms, quorumkit_raft_event* out) {
  return Run(clock, [&] {
    if (!out || deadline_ms < clock->events.Now()) return QUORUMKIT_RAFT_SIM_INVALID;
    if (!clock->events.Advance(deadline_ms)) return QUORUMKIT_RAFT_SIM_EMPTY;

    auto [ticket, flight] = clock->events.Take();
    clock->pending.erase(ticket);
    *out = {ticket, clock->events.Now(), flight && clock->Dropped(*flight)};
    return QUORUMKIT_RAFT_SIM_OK;
  });
}
