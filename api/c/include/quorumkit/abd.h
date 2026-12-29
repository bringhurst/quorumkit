#ifndef QUORUMKIT_ABD_H_
#define QUORUMKIT_ABD_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Can Bob return a name he found at just one server? Select a report,
// copy its tag and bytes, then wait for acknowledgments. The host owns
// all buffers, authenticates senders and keeps each register separate.
// No call keeps a pointer. Only QUORUMKIT_ABD_OK writes an output.
typedef uint64_t quorumkit_abd_peer;

typedef struct {
  uint64_t size;
  uint64_t query_count;
  uint64_t propagation_count;
} quorumkit_abd_configuration;

typedef struct {
  uint64_t counter;  // (0, 0) names the initial bytes. Stop at INT64_MAX.
  quorumkit_abd_peer writer;
} quorumkit_abd_tag;

typedef struct {
  quorumkit_abd_peer owner;
  uint64_t sequence;  // Reserve 1 through INT64_MAX on disk before sending.
} quorumkit_abd_request;

typedef struct {
  quorumkit_abd_peer peer;
  quorumkit_abd_request request;
  quorumkit_abd_tag tag;
} quorumkit_abd_report;

typedef struct {
  quorumkit_abd_peer peer;
  quorumkit_abd_request request;
  quorumkit_abd_tag requested;
  quorumkit_abd_tag saved;
} quorumkit_abd_ack;

typedef enum {
  QUORUMKIT_ABD_OK,
  QUORUMKIT_ABD_INVALID,
  QUORUMKIT_ABD_INCOMPLETE,
  QUORUMKIT_ABD_EXHAUSTED,
  QUORUMKIT_ABD_CONFLICT,
  QUORUMKIT_ABD_BUSY,
  QUORUMKIT_ABD_NOT_WRITER,
  QUORUMKIT_ABD_LOST_RESERVATION,
  QUORUMKIT_ABD_BAD_IMAGE,
  QUORUMKIT_ABD_UNAVAILABLE,
  QUORUMKIT_ABD_STOPPED,
} quorumkit_abd_status;

// A fixed group has 1 to 64 peers numbered from zero. Every query
// quorum must intersect every propagation quorum.
bool quorumkit_abd_valid(quorumkit_abd_configuration group);

// Only an authorized writer can reserve a tag. A single writer passes
// (0, 0) for observed. Save the new counter before sending a copy.
quorumkit_abd_status quorumkit_abd_successor(quorumkit_abd_configuration group, quorumkit_abd_peer writer,
                                             uint64_t reserved, quorumkit_abd_tag observed, quorumkit_abd_tag* next);

// Compare the two byte strings for same_value. On success replace both
// tag and bytes if *replace is true. Acknowledge only after the save.
quorumkit_abd_status quorumkit_abd_install(quorumkit_abd_configuration group, quorumkit_abd_tag stored,
                                           quorumkit_abd_tag incoming, bool same_value, bool* replace);

// Pass one report per responding peer. A null array is valid only for
// count zero. On success *source is a peer number. Copy that peer's
// exact pair. The host checks that equal tags have the same bytes.
quorumkit_abd_status quorumkit_abd_select(quorumkit_abd_configuration group, quorumkit_abd_request request,
                                          const quorumkit_abd_report* reports, size_t count,
                                          quorumkit_abd_peer* source);

// Each server must have saved the requested tag or a later one. Pass
// only replies to this copy, with the same array rules as for a query.
quorumkit_abd_status quorumkit_abd_acknowledged(quorumkit_abd_configuration group, quorumkit_abd_request request,
                                                quorumkit_abd_tag requested, const quorumkit_abd_ack* replies,
                                                size_t count);

#ifdef __cplusplus
}
#endif

#endif  // QUORUMKIT_ABD_H_
