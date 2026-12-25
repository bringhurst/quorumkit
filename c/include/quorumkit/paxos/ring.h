#ifndef QUORUMKIT_PAXOS_RING_H
#define QUORUMKIT_PAXOS_RING_H

#include "quorumkit/paxos.h"

#ifdef __cplusplus
extern "C" {
#endif

// Can C finish the drawing after B disappears? On the path ABCDE, C
// needs [A, B] from B. Only C can announce. D and E relay the decision.
// See Ring Paxos, section 4.3, Algorithm 3.
//
// These rules cover one slot in one fixed group of 1 to 64 honest peers
// numbered from zero. Check the group name and size on packets and disks.
// Authenticate the sender on every hop. Calls borrow the arrays.
typedef struct {
  const uint8_t* peers;
  size_t count;
} quorumkit_paxos_ring_path;

// The first size / 2 + 1 peers vote. The first voter owns the ballot.
// Remaining peers relay the decision. A path can omit group members.
typedef struct {
  uint64_t size;
  uint64_t ballot;
  quorumkit_paxos_ring_path path;
} quorumkit_paxos_ring_route;

bool quorumkit_paxos_ring_valid(quorumkit_paxos_ring_route route);

// Save the whole route with the promise before replying. The owner
// saves first, then asks the remaining voters for their promises.
bool quorumkit_paxos_ring_prepare(quorumkit_paxos_ring_route route, uint64_t peer, uint64_t sender, uint64_t promised);

// Freeze one authenticated reply per voter in path order. Copy the
// command from *source or propose a fresh one if *source == route.size.
// A failed call leaves *source alone.
bool quorumkit_paxos_ring_select(quorumkit_paxos_ring_route route, const quorumkit_paxos_promise* replies, size_t count,
                                 uint64_t* source);

typedef struct {
  quorumkit_paxos_ring_route route;
  uint64_t owner;
  uint64_t slot;
  uint64_t ballot;
  quorumkit_paxos_ring_path passed;
} quorumkit_paxos_ring_packet;

// Only the owner can start a vote with the selected command and an
// empty prefix. Reserve this sender for that local call.
#define QUORUMKIT_PAXOS_RING_LOCAL UINT64_MAX

// Pass the saved route and the ballot of the last vote (zero if empty).
// Compare the whole incoming command with the saved one for same_value.
// On success, save the vote before appending peer to passed and sending
// the packet with the same command to the next voter.
bool quorumkit_paxos_ring_advance(quorumkit_paxos_ring_route pinned, uint64_t peer, uint64_t sender,
                                  quorumkit_paxos_ring_packet packet, uint64_t previous, bool same_value);

// After the save, can this voter announce? The evidence comes from
// honest sends. A list of peer numbers alone cannot prove a decision.
bool quorumkit_paxos_ring_complete(quorumkit_paxos_ring_packet packet, uint64_t peer);

// Accept a decision from the preceding hop on its original path. The
// last voter starts this trip. Stop just before reaching it again.
bool quorumkit_paxos_ring_notice(quorumkit_paxos_ring_packet packet, uint64_t peer, uint64_t sender);

#ifdef __cplusplus
}
#endif

#endif
