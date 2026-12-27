#ifndef QUORUMKIT_PAXOS_H
#define QUORUMKIT_PAXOS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Who can still choose a winner after a crash? Keep a fixed group of 1 to
// 64 peers numbered from zero. Each positive ballot belongs to one proposer
// and names at most one command per slot. See Paxos Made Simple, section 2.2.
typedef struct {
  uint64_t size;
  uint64_t prepare_count;
  uint64_t accept_count;
} quorumkit_paxos_configuration;

// For a group of five, 3/3 and 4/2 both work. A 3/2 prepare could miss
// every peer that accepted the old value.
bool quorumkit_paxos_valid(quorumkit_paxos_configuration group);

// Direct and Ring Paxos number peers from zero. With three peers, A
// owns 1, 4 and 7. Set floor to the highest ballot seen, including the
// saved promise. On success, *next holds this peer's first ballot above
// floor or zero if none remain. Save the new promise before sending
// prepares. Failure leaves *next alone.
bool quorumkit_paxos_next_ballot(uint64_t size, uint64_t peer, uint64_t floor, uint64_t* next);

// Return the peer that owns a positive ballot. Compare it with the
// authenticated sender of a prepare or accept. Invalid input and
// runtime errors return UINT64_MAX.
uint64_t quorumkit_paxos_ballot_owner(uint64_t size, uint64_t ballot);

// Acceptor rules. On success, persist the incoming ballot as the promise
// before replying. A prepare covers every slot. Report each slot's last
// accepted ballot and command from that disk image.
bool quorumkit_paxos_prepare(uint64_t promised, uint64_t ballot);

typedef enum {
  QUORUMKIT_PAXOS_REFUSE,  // Do not acknowledge this vote.
  QUORUMKIT_PAXOS_REPLY,   // A previous save covers this reply.
  QUORUMKIT_PAXOS_SAVE     // Save the vote and raise the promise before replying.
} quorumkit_paxos_vote_action;

// B has a checkpoint through cut. Check the next 65,536 slots through
// INT64_MAX. Use cut zero for a full log and previous zero for an empty
// slot. Compare the whole entry, including its tag and any marker origin.
quorumkit_paxos_vote_action quorumkit_paxos_check_vote(uint64_t cut, uint64_t slot, uint64_t promised,
                                                       uint64_t previous, uint64_t ballot, bool same_entry);

// Start a new journal at {1, 1, 0}. The base covers all changes through
// its sequence. Replay exactly the published bytes that follow it.
typedef struct {
  uint64_t base;
  uint64_t sequence;
  uint64_t bytes;
} quorumkit_paxos_cursor;

// Check the counters before reading the segment. The host still needs
// to verify the base and every complete record through sequence.
bool quorumkit_paxos_cursor_valid(quorumkit_paxos_cursor cursor);

// Pass the size of the new batch, or zero to install a checkpoint. If
// next->bytes is zero, write a new base including the pending changes.
// Otherwise append at current.bytes. A failure leaves *next alone.
bool quorumkit_paxos_plan_save(quorumkit_paxos_cursor current, uint64_t batch_bytes, quorumkit_paxos_cursor* next);

typedef struct {
  uint64_t peer;
  uint64_t ballot;
  uint64_t accepted_ballot;
} quorumkit_paxos_promise;

// Reserve one row per authenticated voter for this ballot. The first
// page reserves the row. Return true for a valid group with exactly
// prepare_count rows. Stop adding voters there. Finish every row
// before calling quorumkit_paxos_select for any slot.
bool quorumkit_paxos_prepare_full(quorumkit_paxos_configuration group, uint64_t rows);

// After every promise in the prepare quorum is complete, pass its cut
// in table order. Use 1 to 64 rows and cuts from zero through INT64_MAX.
// Set here to the local cut. On success, *source is the first row index
// with the greatest cut, or count if here already covers it. Install the
// copy before proposing above the cut. Failure leaves *source alone.
bool quorumkit_paxos_checkpoint_source(uint64_t here, const uint64_t* cuts, size_t count, uint64_t* source);

// Pass one authenticated promise per peer for this ballot and slot.
// Use accepted_ballot zero for no vote. Every vote must predate the
// promise. A duplicate peer invalidates the whole table.
//
// On success, copy the command from *source. If *source equals group.size,
// choose a fresh command. Failure leaves *source alone. Calls borrow the
// arrays for their duration. Each calling thread joins the shared runtime.
bool quorumkit_paxos_select(quorumkit_paxos_configuration group, uint64_t ballot,
                            const quorumkit_paxos_promise* replies, size_t count, uint64_t* source);

// Set bit i only for an authenticated acceptance from peer i for the same
// ballot, slot and command. Replaying a reply leaves its bit set.
bool quorumkit_paxos_learned(quorumkit_paxos_configuration group, uint64_t accepted_by);

// Put ABC upstairs and DEF downstairs. Prepare with ABC or DEF. Choose
// with AD, BE or CF. Bit zero names A. The two lists are {7, 56} and
// {9, 18, 36}. See Flexible Paxos, section 4.3.
typedef struct quorumkit_paxos_families quorumkit_paxos_families;

// Copy 1 to 64 minimal masks per phase in increasing order. Check that
// every prepare meets every accept set. Return NULL on failure. Use one
// thread for the handle's lifetime and destroy it after the last call.
quorumkit_paxos_families* quorumkit_paxos_families_create(uint64_t size, const uint64_t* prepares, size_t prepare_count,
                                                          const uint64_t* accepts, size_t accept_count);
void quorumkit_paxos_families_destroy(quorumkit_paxos_families* group);

// Count only authenticated replies for the same ballot. A successful
// prepare identifies enough responders. Collect their complete promises
// before selecting a command for any slot.
bool quorumkit_paxos_families_prepared(const quorumkit_paxos_families* group, uint64_t promised_by);

// Same command table and failure rules as quorumkit_paxos_select.
bool quorumkit_paxos_families_select(const quorumkit_paxos_families* group, uint64_t ballot,
                                     const quorumkit_paxos_promise* replies, size_t count, uint64_t* source);

// As in quorumkit_paxos_learned, all votes must match this slot and proposal.
bool quorumkit_paxos_families_learned(const quorumkit_paxos_families* group, uint64_t accepted_by);

#ifdef __cplusplus
}
#endif

#endif
