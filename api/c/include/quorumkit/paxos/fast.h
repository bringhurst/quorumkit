#ifndef QUORUMKIT_PAXOS_FAST_H
#define QUORUMKIT_PAXOS_FAST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A and C voted for Steve. B voted for Shirley. If four votes win,
// could D and E have settled the drawing? Give the coordinator the
// three promises, including the names. See Fast Paxos, Figure 2.
//
// One slot, 1 to 64 honest peers numbered from zero. Check the fixed
// group and voting rules on every disk and packet. Authenticate senders.
// Peer 0 owns rounds 1 and 2, peer 1 owns 3 and 4, and so on around the
// group. Odd rounds are fast. Recover with a new even round. Never wrap.
typedef struct {
  uint64_t size;
  uint64_t prepare_count;
  uint64_t classic_count;
  uint64_t fast_count;
} quorumkit_paxos_fast_configuration;

bool quorumkit_paxos_fast_valid(quorumkit_paxos_fast_configuration group);

typedef enum {
  QUORUMKIT_PAXOS_NO_ROUND,
  QUORUMKIT_PAXOS_FAST_ROUND,
  QUORUMKIT_PAXOS_CLASSIC_ROUND
} quorumkit_paxos_round_kind;

// Return NO_ROUND for zero or a runtime failure. Only a fast round
// can invite applicants to propose directly.
quorumkit_paxos_round_kind quorumkit_paxos_fast_kind(uint64_t round);

// Set floor to the highest round seen, including the saved promise.
// On success, *next holds this peer's first round of the requested
// kind above floor or zero if none remain. Failure leaves *next alone.
bool quorumkit_paxos_fast_next_round(uint64_t size, uint64_t peer, uint64_t floor, quorumkit_paxos_round_kind requested,
                                     uint64_t* next);

// Save the new promise before replying. The coordinator saves its own
// promise first. A restart abandons any prepare in progress.
bool quorumkit_paxos_fast_prepare(quorumkit_paxos_fast_configuration group, uint64_t peer, uint64_t sender,
                                  uint64_t promised, uint64_t round);

#define QUORUMKIT_PAXOS_FAST_MAX_BYTES 1024

// The host owns the bytes. A zero length is a real command and needs
// no buffer. No call keeps a pointer after it returns.
typedef struct {
  const uint8_t* bytes;
  size_t size;
} quorumkit_paxos_fast_command;

typedef struct {
  uint64_t round;
  quorumkit_paxos_fast_command command;
} quorumkit_paxos_fast_vote;

typedef struct {
  uint64_t peer;
  uint64_t round;
  quorumkit_paxos_fast_vote previous;  // Round zero and no bytes for an empty slot.
} quorumkit_paxos_fast_promise;

// Freeze one promise per voter. Issue just one invitation per prepared
// round. Pass NULL for fresh to invite direct proposals in a fast round.
// An earlier vote can force a name in either kind of round. On success
// *fixed points into replies or to fresh, or is NULL for direct proposals.
// Copy a fixed command before releasing the inputs. Failure leaves *fixed alone.
bool quorumkit_paxos_fast_invite(quorumkit_paxos_fast_configuration group, uint64_t coordinator, uint64_t round,
                                 const quorumkit_paxos_fast_promise* replies, size_t count,
                                 const quorumkit_paxos_fast_command* fresh, const quorumkit_paxos_fast_command** fixed);

// Match the invitation from sender to incoming.round. Pass NULL for
// fixed only when the coordinator invited direct proposals. In that
// case the applicant sends the command. On success save the incoming
// round as the promise and the whole vote before reporting it.
bool quorumkit_paxos_fast_cast(quorumkit_paxos_fast_configuration group, uint64_t peer, uint64_t sender,
                               uint64_t promised, quorumkit_paxos_fast_vote previous,
                               const quorumkit_paxos_fast_command* fixed, quorumkit_paxos_fast_vote incoming);

// Set bit i only for peer i's vote in this round for the same command.
// Keep a separate mask for each competing command.
bool quorumkit_paxos_fast_learned(quorumkit_paxos_fast_configuration group, uint64_t round, uint64_t accepted_by);

#ifdef __cplusplus
}
#endif

#endif
