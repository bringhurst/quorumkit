#ifndef QUORUMKIT_SWIM_H_
#define QUORUMKIT_SWIM_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A heard no reply from C. Can B reach it? Ask B to try. If the probe
// times out, A can suspect C. No report changes a voting group. See
// SWIM §§3.1 and 4. One handle owns one observer on one thread.
typedef struct quorumkit_swim quorumkit_swim;

#define QUORUMKIT_SWIM_MAX_PEERS 512
#define QUORUMKIT_SWIM_MAX_HELPERS 16
#define QUORUMKIT_SWIM_MAX_PACKET 1143

typedef enum {
  QUORUMKIT_SWIM_OK,
  QUORUMKIT_SWIM_INVALID,
  QUORUMKIT_SWIM_EXHAUSTED,
  QUORUMKIT_SWIM_UNAVAILABLE
} quorumkit_swim_status;

typedef enum {
  QUORUMKIT_SWIM_ALIVE,
  QUORUMKIT_SWIM_SUSPECT,
  QUORUMKIT_SWIM_DEAD,
  QUORUMKIT_SWIM_LEFT
} quorumkit_swim_health;

typedef struct {
  uint64_t subject;
  uint64_t incarnation;
  quorumkit_swim_health state;
} quorumkit_swim_report;

typedef struct {
  uint64_t observer;
  quorumkit_swim_report report;
  uint64_t observed_at;
} quorumkit_swim_view;

typedef struct {
  uint64_t node;
  uint64_t boot;
  uint64_t wait;    // Positive time to wait before asking for help.
  uint64_t period;  // At least three times wait. Also the probe deadline from its start.
  uint64_t grace;   // Positive time from first suspicion to local expiry.
  uint64_t copies;  // Maximum sends per report, including lost packets.
  uint64_t room;    // Report slots per packet, 0 to 64. Agree across all links.
} quorumkit_swim_options;

typedef struct {
  uint64_t to;
  const uint8_t* data;
  size_t size;
} quorumkit_swim_packet;

typedef enum { QUORUMKIT_SWIM_ASK, QUORUMKIT_SWIM_DEADLINE, QUORUMKIT_SWIM_EXPIRE } quorumkit_swim_timer_kind;

typedef struct {
  quorumkit_swim_timer_kind kind;
  uint64_t observer;
  uint64_t subject;
  uint64_t boot;
  uint64_t sequence;
  uint64_t incarnation;
  uint64_t due;
} quorumkit_swim_timer;

typedef enum { QUORUMKIT_SWIM_MISSED, QUORUMKIT_SWIM_DIRECT, QUORUMKIT_SWIM_RELAYED } quorumkit_swim_outcome;

typedef struct {
  quorumkit_swim_outcome outcome;
  uint64_t observer;
  uint64_t subject;
  uint64_t boot;
  uint64_t sequence;
  uint64_t incarnation;  // Sampled at probe start.
  uint64_t started;
  uint64_t deadline;
  uint64_t observed_at;
  uint64_t via;  // Helper ID for RELAYED only.
} quorumkit_swim_result;

// Send or drop each packet once. Replace the whole timer set. Open
// returns every remote row. Later steps list only changed rows. Copy
// anything you need past the next successful call or close.
typedef struct {
  uint64_t incarnation;  // Local node's current incarnation.
  const quorumkit_swim_packet* packets;
  size_t packet_count;
  const quorumkit_swim_timer* timers;
  size_t timer_count;
  const quorumkit_swim_view* changes;
  size_t change_count;
  const quorumkit_swim_result* result;  // Set only on the step that finishes a probe.
} quorumkit_swim_step;

// Use fresh node and boot IDs on restart. Pass up to MAX_PEERS distinct
// remote IDs from trusted discovery. Use one monotone clock throughout.
// Inputs are borrowed for one call. Only OK changes the detector or its
// outputs. Stop on EXHAUSTED. Open, use and close on the same thread.
quorumkit_swim_status quorumkit_swim_open(const quorumkit_swim_options* options, uint64_t now,
                                          const quorumkit_swim_report* others, size_t count, quorumkit_swim** handle,
                                          quorumkit_swim_step* step);

// Start one probe per period. Pick distinct live or suspected nodes.
// Pass up to MAX_HELPERS helpers. A direct probe needs none.
quorumkit_swim_status quorumkit_swim_probe(quorumkit_swim* handle, uint64_t now, uint64_t subject,
                                           const uint64_t* helpers, size_t count, quorumkit_swim_step* step);

// Authenticate the hop and protect the whole datagram. Use the verified
// sender ID here. Check endpoints and limit probe traffic at the host.
quorumkit_swim_status quorumkit_swim_receive(quorumkit_swim* handle, uint64_t now, uint64_t sender, const uint8_t* data,
                                             size_t size, quorumkit_swim_step* step);

// Pass the original token and the time the observer actually woke up.
quorumkit_swim_status quorumkit_swim_timeout(quorumkit_swim* handle, uint64_t now, const quorumkit_swim_timer* timer,
                                             quorumkit_swim_step* step);

// Pass a trusted update about a known peer. On orderly leave, publish
// LEFT at the local incarnation through discovery and close the handle.
quorumkit_swim_status quorumkit_swim_notice(quorumkit_swim* handle, uint64_t now, const quorumkit_swim_report* report,
                                            quorumkit_swim_step* step);

// Release the handle and all borrowed views. Discard the handle on success.
quorumkit_swim_status quorumkit_swim_close(quorumkit_swim* handle);

#ifdef __cplusplus
}
#endif

#endif  // QUORUMKIT_SWIM_H_
