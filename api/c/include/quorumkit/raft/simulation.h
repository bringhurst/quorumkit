#ifndef QUORUMKIT_RAFT_SIMULATION_H
#define QUORUMKIT_RAFT_SIMULATION_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Did the correction survive? Submit a name, crash the leader and
// ask the next leader for a quorum read. Each call runs the Raft drivers
// on one thread with a virtual clock, delayed messages and in-memory disks.
// See Ongaro's thesis, sections 3.6 and 6.4.
typedef struct quorumkit_raft_simulation quorumkit_raft_simulation;

typedef enum {
  QUORUMKIT_RAFT_SIM_OK,
  QUORUMKIT_RAFT_SIM_EMPTY,        // No application event is pending.
  QUORUMKIT_RAFT_SIM_INVALID,      // Bad argument, foreign group or stale peer.
  QUORUMKIT_RAFT_SIM_NOT_LEADER,   // The peer refused this call.
  QUORUMKIT_RAFT_SIM_TIMED_OUT,    // A wait or read ran out of virtual time.
  QUORUMKIT_RAFT_SIM_UNKNOWN,      // An admitted write may still commit.
  QUORUMKIT_RAFT_SIM_NEEDS_APPLY,  // The current call needs an application callback.
  QUORUMKIT_RAFT_SIM_STOPPED       // Close the group. A write may have committed.
} quorumkit_raft_sim_status;

typedef struct {
  uint64_t group;
  uint64_t id;
  uint64_t generation;
} quorumkit_raft_sim_peer;

typedef struct {
  uint64_t group;
  uint64_t term;
  uint64_t index;
} quorumkit_raft_sim_position;

typedef enum {
  QUORUMKIT_RAFT_SIM_APPLY,     // Apply one command to this voter.
  QUORUMKIT_RAFT_SIM_VALIDATE,  // Decode a snapshot into private state.
  QUORUMKIT_RAFT_SIM_ACTIVATE   // Replace the state with the decoded copy.
} quorumkit_raft_sim_kind;

typedef struct {
  quorumkit_raft_sim_peer peer;
  quorumkit_raft_sim_position position;
  uint64_t ticket;
  quorumkit_raft_sim_kind kind;
  // Save this application result for the pending submit. Return it to
  // the caller only when finish reports OK at this position.
  int submitted;
  const uint8_t* data;
  size_t size;
} quorumkit_raft_sim_event;

typedef struct {
  quorumkit_raft_sim_peer peer;          // wait_for_leader or restart
  quorumkit_raft_sim_position position;  // submit
} quorumkit_raft_sim_result;

// Create a group with 1 to 64 voters numbered from zero.
// Use the same seed and calls to repeat a schedule. Stay on the opening
// thread. Close once to discard the group, its disks and its network.
quorumkit_raft_sim_status quorumkit_raft_sim_open(uint64_t voters, uint64_t seed, quorumkit_raft_simulation** out);
void quorumkit_raft_sim_close(quorumkit_raft_simulation* sim);

// A call that returns NEEDS_APPLY has paused. Read the pending event,
// run its callback and pass its ticket to finish. Repeat on NEEDS_APPLY.
// No other operation can start during this drain. Only OK writes outputs.
// Finish returns the original call's status and result under its original
// deadline. Never repeat an admitted write to resume a wait.
//
// The bytes last until finish or close. ACTIVATE has no bytes. Reading
// an event again never accepts it. One ticket completes one callback for
// one open voter. Close the group on any callback failure. A proposed
// write can still have committed. No reply leaves before the last finish.
quorumkit_raft_sim_status quorumkit_raft_sim_pending(quorumkit_raft_simulation* sim, quorumkit_raft_sim_event* out);
quorumkit_raft_sim_status quorumkit_raft_sim_finish(quorumkit_raft_simulation* sim, uint64_t ticket,
                                                    quorumkit_raft_sim_result* out);

// Count queued requests and replies without advancing time. Packets
// stay in flight across a crash. Timers and transport errors do not count.
quorumkit_raft_sim_status quorumkit_raft_sim_in_flight(quorumkit_raft_simulation* sim, uint64_t* packets);

// All waits take 1 to 60,000 virtual milliseconds. A ready leader has
// applied its opening entry. A fresh read still needs its own quorum.
quorumkit_raft_sim_status quorumkit_raft_sim_wait_for_leader(quorumkit_raft_simulation* sim, uint64_t timeout_ms,
                                                             quorumkit_raft_sim_peer* out);
quorumkit_raft_sim_status quorumkit_raft_sim_voter(quorumkit_raft_simulation* sim, uint64_t id,
                                                   quorumkit_raft_sim_peer* out);

// Borrow up to 65,536 bytes for this call. Match the returned position
// and peer in the apply stream to find the result for this caller.
quorumkit_raft_sim_status quorumkit_raft_sim_submit(quorumkit_raft_simulation* sim, quorumkit_raft_sim_peer leader,
                                                    const uint8_t* data, size_t size, uint64_t timeout_ms,
                                                    quorumkit_raft_sim_position* out);
quorumkit_raft_sim_status quorumkit_raft_sim_read_with_quorum(quorumkit_raft_simulation* sim,
                                                              quorumkit_raft_sim_peer leader, uint64_t timeout_ms);

// Wait for a peer to apply through a log position. Its state may
// include later commands. This call makes no freshness check.
quorumkit_raft_sim_status quorumkit_raft_sim_read_at_least(quorumkit_raft_simulation* sim, quorumkit_raft_sim_peer peer,
                                                           quorumkit_raft_sim_position position, uint64_t timeout_ms);

// Freeze this voter's application state at its current applied position.
// Copy up to 64 MiB before returning. All voters must read the same
// format. A repeated cut or a voter with no applied entry returns INVALID.
quorumkit_raft_sim_status quorumkit_raft_sim_save(quorumkit_raft_simulation* sim, quorumkit_raft_sim_peer peer,
                                                  const uint8_t* data, size_t size);

// Discard the peer's application state on crash. Restart on the same disk.
// Start with the initial state and activate any published snapshot. Wait
// for commitment of later entries with read_at_least or a quorum read.
quorumkit_raft_sim_status quorumkit_raft_sim_crash(quorumkit_raft_simulation* sim, quorumkit_raft_sim_peer peer);
quorumkit_raft_sim_status quorumkit_raft_sim_restart(quorumkit_raft_simulation* sim, quorumkit_raft_sim_peer crashed,
                                                     quorumkit_raft_sim_peer* out);

#ifdef __cplusplus
}
#endif

#endif
