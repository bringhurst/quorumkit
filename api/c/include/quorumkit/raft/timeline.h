// Run several groups of host-driven Raft peers on one virtual clock.
#ifndef QUORUMKIT_RAFT_TIMELINE_H
#define QUORUMKIT_RAFT_TIMELINE_H

#include <stdbool.h>
#include <stdint.h>

#include "quorumkit/raft/simulation.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct quorumkit_raft_timeline quorumkit_raft_timeline;

typedef struct {
  uint64_t ticket;
  uint64_t time_ms;
  bool dropped;
} quorumkit_raft_event;

// Drive the clock on its opening thread. Close once on any thread after
// the last call returns.
// All times are absolute virtual milliseconds on this clock. Only OK writes
// an output. After STOPPED, close the clock and discard outstanding work.
quorumkit_raft_sim_status quorumkit_raft_timeline_open(uint64_t start_ms, quorumkit_raft_timeline** out);
void quorumkit_raft_timeline_close(quorumkit_raft_timeline* clock);

// Group and peer names are nonempty, NUL-terminated strings of at most
// 1024 bytes. The clock copies them. Each group has its own delay stream
// and link failures. Reopening a name gives it a fresh group ID.
quorumkit_raft_sim_status quorumkit_raft_timeline_join(quorumkit_raft_timeline* clock, const char* name, uint64_t seed,
                                                       uint64_t* group);
quorumkit_raft_sim_status quorumkit_raft_timeline_leave(quorumkit_raft_timeline* clock, uint64_t group);

// Isolate a peer in both directions or cut a single directed link.
// These faults survive peer restarts. Heal restores every link in the group.
quorumkit_raft_sim_status quorumkit_raft_timeline_isolate(quorumkit_raft_timeline* clock, uint64_t group,
                                                          const char* peer);
quorumkit_raft_sim_status quorumkit_raft_timeline_isolated(quorumkit_raft_timeline* clock, uint64_t group,
                                                           const char* peer, bool* out);
quorumkit_raft_sim_status quorumkit_raft_timeline_cut(quorumkit_raft_timeline* clock, uint64_t group, const char* from,
                                                      const char* to);
quorumkit_raft_sim_status quorumkit_raft_timeline_heal(quorumkit_raft_timeline* clock, uint64_t group);

// Keep the callback or packet in the host, keyed by the returned ticket.
// Tickets start at one and increase for the life of this clock. An overdue
// timer runs at the current time, after work already queued for that tick.
quorumkit_raft_sim_status quorumkit_raft_timeline_schedule(quorumkit_raft_timeline* clock, uint64_t at_ms,
                                                           uint64_t* ticket);

// Reserve this directed link in this group for transmission_ms. Zero
// adds no work. Each packet waits for earlier transmissions, then takes
// another 1 to 14 ms to arrive. Allow room for all 14 ms before UINT64_MAX.
// A link cut at send returns EMPTY without spending credit or randomness.
// A later cut or cancellation cannot give back time on the link. Check
// the destination's current process on delivery. Replies travel separately.
quorumkit_raft_sim_status quorumkit_raft_timeline_transmit(quorumkit_raft_timeline* clock, uint64_t group,
                                                           const char* from, const char* to, uint64_t transmission_ms,
                                                           uint64_t* ticket);

// Count packets queued in just this group, including any that a link
// failure will drop on delivery. Timers and canceled packets do not count.
quorumkit_raft_sim_status quorumkit_raft_timeline_in_flight(quorumkit_raft_timeline* clock, uint64_t group,
                                                            uint64_t* packets);

// Remove a pending timer or packet. EMPTY means the ticket is no longer queued.
quorumkit_raft_sim_status quorumkit_raft_timeline_cancel(quorumkit_raft_timeline* clock, uint64_t ticket);

// Take one event at or before the deadline. Break ties in ticket order.
// Release the host's copy even if a link failed or the group left in flight
// (dropped). EMPTY advances to the deadline. A past deadline is invalid.
quorumkit_raft_sim_status quorumkit_raft_timeline_next(quorumkit_raft_timeline* clock, uint64_t deadline_ms,
                                                       quorumkit_raft_event* out);

#ifdef __cplusplus
}
#endif

#endif
