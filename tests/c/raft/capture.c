// The fee book and the printer share a capture slot. A worker holds a
// frozen total of 7 when a second fee arrives. Which image can it publish?
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _XOPEN_SOURCE 700
#endif

#include "quorumkit/raft/capture.h"

#include <assert.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

typedef quorumkit_raft_peer Peer;
typedef quorumkit_raft_capture_pool Pool;
typedef quorumkit_raft_capture_request Request;
typedef quorumkit_raft_capture_admission Admission;
typedef quorumkit_raft_log_position Position;
typedef quorumkit_raft_bytes Bytes;

static const quorumkit_raft_capture_limits limits = {1, 1 << 20, 1 << 20, 4096, 0, 0};
static const uint8_t seven = 7;
static const Bytes first = {&seven, 1};

static Peer* Open(const char* group, bool create) {
  const char* voters[] = {"a"};
  quorumkit_raft_peer_options options = {group, "a", group, QUORUMKIT_RAFT_REOPEN, {0}, "total/1"};
  if (create) {
    options.start = QUORUMKIT_RAFT_BOOTSTRAP;
    options.voters = (quorumkit_raft_peer_names){voters, 1};
  }
  Peer* peer;
  assert(quorumkit_raft_peer_open(&options, 0, &peer) == QUORUMKIT_RAFT_PEER_OK);
  return peer;
}

static quorumkit_raft_peer_view View(Peer* peer) {
  quorumkit_raft_peer_view view;
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  return view;
}

static void Drain(Peer* peer) {
  quorumkit_raft_effect effect;
  assert(quorumkit_raft_peer_next(peer, &effect) == QUORUMKIT_RAFT_PEER_EMPTY);
}

static Position Charge(Peer* peer, uint64_t now, uint8_t fee) {
  Position edit;
  assert(quorumkit_raft_peer_submit(peer, now, View(peer).term, (Bytes){&fee, 1}, &edit) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_effect effect;
  assert(quorumkit_raft_peer_next(peer, &effect) == QUORUMKIT_RAFT_PEER_OK);
  assert(effect.kind == QUORUMKIT_RAFT_APPLY && effect.position.index == edit.index);
  assert(effect.bytes.size == 1 && effect.bytes.data[0] == fee);
  return edit;
}

static Admission Ask(Peer* peer, Pool* pool, uint64_t now, Request request, uint8_t outcome) {
  Admission result;
  assert(quorumkit_raft_peer_reserve_capture(peer, pool, now, &request, &result) == QUORUMKIT_RAFT_PEER_OK);
  assert(result.outcome == outcome);
  assert((result.ticket != NULL) == (outcome == QUORUMKIT_RAFT_CAPTURE_RESERVED));
  return result;
}

static void TwoBooks(void) {
  Pool* pool = NULL;
  quorumkit_raft_capture_limits bad = limits;
  bad.bytes_per_second = 100;
  assert(quorumkit_raft_capture_pool_open(&bad, &pool) == QUORUMKIT_RAFT_PEER_INVALID && !pool);
  assert(quorumkit_raft_capture_pool_open(&limits, &pool) == QUORUMKIT_RAFT_PEER_OK);
  Peer* fees = Open("fees", true);
  Peer* print = Open("print", true);
  const uint64_t now = 3000;
  assert(View(fees).deadline_ms <= now && View(print).deadline_ms <= now);
  assert(quorumkit_raft_peer_tick(fees, now) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_tick(print, now) == QUORUMKIT_RAFT_PEER_OK);

  Request request = {.policy = {.max_log_entries = {true, 2}, .min_gap = 1},
                     .check = QUORUMKIT_RAFT_SNAPSHOT_ROUTINE,
                     .max_state_bytes = 1,
                     .host_bytes = 64,
                     .growth_bytes = 4096,
                     .block_bytes = 4096,
                     .deadline_ms = now + 100,
                     .has_free_bytes = true,
                     .free_bytes = 1 << 20};
  assert(quorumkit_raft_peer_pace_snapshot_transfers(NULL, 4096, 68 << 20) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_pace_snapshot_transfers(fees, 0, 68 << 20) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_pace_snapshot_transfers(fees, 4096, 0) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_pace_snapshot_transfers(fees, 4096, 68 << 20) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_pace_snapshot_transfers(fees, 4096, 68 << 20) == QUORUMKIT_RAFT_PEER_INVALID);

  Ask(fees, pool, now, request, QUORUMKIT_RAFT_CAPTURE_WAIT);
  const Position edit = Charge(fees, now, 7);
  Admission untouched = {.index = 99};
  assert(quorumkit_raft_peer_reserve_capture(fees, pool, now, &request, &untouched) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(quorumkit_raft_peer_pace_snapshot_transfers(fees, 4096, 68 << 20) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(untouched.index == 99);
  quorumkit_raft_capture_interest interest = {.wanted = 99};
  assert(quorumkit_raft_peer_request_capture(fees, now, 0, &interest) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(interest.wanted == 99);
  Drain(fees);

  assert(quorumkit_raft_peer_request_capture(fees, now, 0, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_request_capture(fees, now, INT64_MAX, &interest) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(interest.wanted == 99);
  assert(quorumkit_raft_peer_request_capture(fees, now, 3, &interest) == QUORUMKIT_RAFT_PEER_OK);
  assert(interest.place == QUORUMKIT_RAFT_DEMAND_BEHIND && !interest.wait.instance && !interest.wanted);

  request.has_grace = true;
  request.grace = (quorumkit_raft_snapshot_grace){50, 0};
  assert(quorumkit_raft_peer_reserve_capture(fees, pool, now, &request, &untouched) == QUORUMKIT_RAFT_PEER_INVALID);
  request.grace.max_log_bytes = 4096;
  request.has_free_bytes = false;
  Ask(fees, pool, now, request, QUORUMKIT_RAFT_CAPTURE_UNKNOWN_SPACE);
  request.has_free_bytes = true;
  const Admission frozen = Ask(fees, pool, now, request, QUORUMKIT_RAFT_CAPTURE_RESERVED);
  assert(frozen.index == edit.index && frozen.trigger == QUORUMKIT_RAFT_PLAN_ENTRIES);
  assert(quorumkit_raft_peer_request_capture(fees, now, 0, &interest) == QUORUMKIT_RAFT_PEER_OK);
  assert(interest.place == QUORUMKIT_RAFT_DEMAND_JOIN && interest.wanted == edit.index);
  const quorumkit_raft_capture_wait bob = interest.wait;
  assert(bob.instance && bob.target == edit.index);
  assert(quorumkit_raft_peer_check_capture(print, now, bob, &interest) == QUORUMKIT_RAFT_PEER_STALE);
  assert(interest.wait.instance == bob.instance && interest.wait.target == bob.target);
  Ask(fees, pool, now, request, QUORUMKIT_RAFT_CAPTURE_RUNNING);
  Charge(print, now, 7);
  Drain(print);
  Ask(print, pool, now, request, QUORUMKIT_RAFT_CAPTURE_FULL);

  // The wrong group cannot spend the fee book's ticket. A newer fee
  // then prevents the original writer from publishing through index 3.
  Position cut = {99, 99};
  assert(quorumkit_raft_peer_publish_capture(print, now, frozen.ticket, first, &cut) == QUORUMKIT_RAFT_PEER_STALE);
  const Position later = Charge(fees, now, 2);
  Drain(fees);
  assert(quorumkit_raft_peer_request_capture(fees, now, 0, &interest) == QUORUMKIT_RAFT_PEER_OK);
  assert(interest.place == QUORUMKIT_RAFT_DEMAND_DEFER && interest.wanted == later.index);
  const quorumkit_raft_capture_wait carol = interest.wait;
  assert(carol.target == later.index && carol.instance == bob.instance);
  assert(quorumkit_raft_peer_publish_capture(fees, now, frozen.ticket, first, &cut) == QUORUMKIT_RAFT_PEER_STALE);
  Drain(fees);
  assert(quorumkit_raft_peer_publish_capture(fees, now, frozen.ticket, first, &cut) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(cut.term == 99 && cut.index == 99);

  // The worker still owns the input. A stale answer spends its right
  // to publish. Only closing the ticket returns its memory and slot.
  Ask(print, pool, now, request, QUORUMKIT_RAFT_CAPTURE_FULL);
  const uint8_t total = 9;
  assert(quorumkit_raft_peer_snapshot(fees, now, (Bytes){&total, 1}) == QUORUMKIT_RAFT_PEER_BUSY);
  Drain(fees);
  quorumkit_raft_capture_ticket_close(frozen.ticket);
  assert(quorumkit_raft_peer_check_capture(fees, now, bob, &interest) == QUORUMKIT_RAFT_PEER_OK);
  assert(interest.place == QUORUMKIT_RAFT_DEMAND_READY && interest.wait.target == edit.index);
  assert(interest.wanted == later.index && !interest.base.index);

  const Admission canceled = Ask(print, pool, now, request, QUORUMKIT_RAFT_CAPTURE_RESERVED);
  quorumkit_raft_capture_ticket_close(canceled.ticket);
  request.minimum = later.index + 1;
  Ask(fees, pool, now, request, QUORUMKIT_RAFT_CAPTURE_BEHIND);
  request.minimum = interest.wanted;
  const Admission short_job = Ask(fees, pool, now, request, QUORUMKIT_RAFT_CAPTURE_RESERVED);
  const uint8_t oversized[] = {7, 2};
  assert(quorumkit_raft_peer_publish_capture(fees, now, short_job.ticket, (Bytes){oversized, 2}, &cut) ==
         QUORUMKIT_RAFT_PEER_SNAPSHOT_TOO_LARGE);
  Ask(fees, pool, now, request, QUORUMKIT_RAFT_CAPTURE_RUNNING);
  quorumkit_raft_capture_ticket_close(short_job.ticket);

  const Admission current = Ask(fees, pool, now, request, QUORUMKIT_RAFT_CAPTURE_RESERVED);
  assert(quorumkit_raft_peer_publish_capture(fees, now, current.ticket, (Bytes){&total, 1}, &cut) ==
         QUORUMKIT_RAFT_PEER_OK);
  Drain(fees);
  assert(cut.index == later.index && cut.term == later.term);
  assert(quorumkit_raft_peer_check_capture(fees, now, carol, &interest) == QUORUMKIT_RAFT_PEER_OK);
  assert(interest.place == QUORUMKIT_RAFT_DEMAND_COVERED && !interest.wanted && !interest.wait.instance);
  assert(interest.base.term == cut.term && interest.base.index == cut.index);
  assert(quorumkit_raft_peer_check_capture(fees, now, bob, &interest) == QUORUMKIT_RAFT_PEER_OK);
  assert(interest.place == QUORUMKIT_RAFT_DEMAND_COVERED && interest.base.index == cut.index);
  request.minimum = 0;
  Ask(print, pool, now, request, QUORUMKIT_RAFT_CAPTURE_FULL);
  quorumkit_raft_capture_ticket_close(current.ticket);
  assert(Ask(fees, pool, now, request, QUORUMKIT_RAFT_CAPTURE_UNCHANGED).index == cut.index);
  quorumkit_raft_snapshot_saves saves;
  assert(quorumkit_raft_peer_take_saves(fees, &saves) == QUORUMKIT_RAFT_PEER_OK);
  assert(saves.count == 1 && saves.records[0].cut.index == cut.index && !saves.dropped);
  assert(saves.records[0].trigger == QUORUMKIT_RAFT_PLAN_ENTRIES);
  quorumkit_raft_peer_close(fees);

  // The ticket outlives both handles. Even a new owner of the same disk
  // at the same clock reading cannot finish the old job.
  const Admission old = Ask(print, pool, now, request, QUORUMKIT_RAFT_CAPTURE_RESERVED);
  assert(quorumkit_raft_peer_request_capture(print, now, 0, &interest) == QUORUMKIT_RAFT_PEER_OK);
  const quorumkit_raft_capture_wait waiting = interest.wait;
  quorumkit_raft_capture_pool_close(pool);
  quorumkit_raft_peer_close(print);
  print = Open("print", false);
  assert(quorumkit_raft_peer_check_capture(print, now, waiting, &interest) == QUORUMKIT_RAFT_PEER_STALE);
  assert(quorumkit_raft_peer_publish_capture(print, now, old.ticket, first, &cut) == QUORUMKIT_RAFT_PEER_STALE);
  quorumkit_raft_capture_ticket_close(old.ticket);
  quorumkit_raft_peer_close(print);

  fees = Open("fees", false);
  quorumkit_raft_effect image;
  assert(quorumkit_raft_peer_next(fees, &image) == QUORUMKIT_RAFT_PEER_OK);
  assert(image.kind == QUORUMKIT_RAFT_PREPARE_IMAGE && image.position.index == later.index);
  assert(image.bytes.size == 1 && image.bytes.data[0] == 9);
  quorumkit_raft_peer_close(fees);
}

// A opened two seconds before B. Both jobs debit the same volume at
// tick 5000. After A cancels it takes a full second to refill the burst.
static void OpeningClocks(void) {
  const uint64_t stage = 66 * 4096;  // One state byte and the largest joint roster.
  quorumkit_raft_capture_limits paced = limits;
  paced.bytes_per_second = stage;
  paced.burst_bytes = stage;
  Pool* pool;
  assert(quorumkit_raft_capture_pool_open(&paced, &pool) == QUORUMKIT_RAFT_PEER_OK);
  Peer* a = Open("early", true);
  Peer* b = Open("late", true);
  assert(quorumkit_raft_peer_tick(a, 5000) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_tick(b, 3000) == QUORUMKIT_RAFT_PEER_OK);
  Charge(a, 5000, 7);
  Charge(b, 3000, 7);
  Drain(a);
  Drain(b);

  Request request = {.policy = {.min_gap = 1},
                     .check = QUORUMKIT_RAFT_SNAPSHOT_MANUAL,
                     .max_state_bytes = 1,
                     .host_bytes = 64,
                     .block_bytes = 4096,
                     .deadline_ms = 5100,
                     .has_free_bytes = true,
                     .free_bytes = 1 << 20,
                     .has_pool_ms = true,
                     .pool_ms = 5000};
  const Admission first_job = Ask(a, pool, 5000, request, QUORUMKIT_RAFT_CAPTURE_RESERVED);
  quorumkit_raft_capture_ticket_close(first_job.ticket);

  // Use B's own deadline, even though the pool tick already exceeds it.
  request.deadline_ms = 4001;
  assert(Ask(b, pool, 3000, request, QUORUMKIT_RAFT_CAPTURE_PACED).retry_ms == 6000);
  request.pool_ms = 5999;
  assert(Ask(b, pool, 3999, request, QUORUMKIT_RAFT_CAPTURE_PACED).retry_ms == 6000);
  request.pool_ms = 6000;
  const Admission retry = Ask(b, pool, 4000, request, QUORUMKIT_RAFT_CAPTURE_RESERVED);
  Position cut;
  assert(quorumkit_raft_peer_publish_capture(b, 4000, retry.ticket, first, &cut) == QUORUMKIT_RAFT_PEER_OK);
  Drain(b);
  assert(cut.index == 2);
  quorumkit_raft_capture_ticket_close(retry.ticket);
  quorumkit_raft_peer_close(b);
  quorumkit_raft_peer_close(a);
  quorumkit_raft_capture_pool_close(pool);
}

static void FailedPublication(void) {
  Pool* pool;
  assert(quorumkit_raft_capture_pool_open(&limits, &pool) == QUORUMKIT_RAFT_PEER_OK);
  Peer* a = Open("fault", true);
  const uint64_t now = View(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  const Position edit = Charge(a, now, 7);
  Drain(a);

  Request request = {.policy = {.min_gap = 1},
                     .check = QUORUMKIT_RAFT_SNAPSHOT_MANUAL,
                     .max_state_bytes = 1,
                     .host_bytes = 64,
                     .block_bytes = 4096,
                     .deadline_ms = now + 1,
                     .has_free_bytes = true,
                     .free_bytes = 1 << 20};
  const Admission last = Ask(a, pool, now, request, QUORUMKIT_RAFT_CAPTURE_RESERVED);
  Position cut = {99, 99};
  assert(quorumkit_raft_peer_publish_capture(a, now + 1, last.ticket, first, &cut) == QUORUMKIT_RAFT_PEER_STALE);
  Drain(a);
  assert(cut.index == 99 && View(a).applied == edit.index);
  request.deadline_ms = now + 10;
  Ask(a, pool, now + 1, request, QUORUMKIT_RAFT_CAPTURE_RUNNING);
  quorumkit_raft_capture_ticket_close(last.ticket);
  request.deadline_ms = now + 1;
  Ask(a, pool, now + 1, request, QUORUMKIT_RAFT_CAPTURE_EXPIRED);

  // A new reservation can use the slot. Only the failed write reaches
  // the save report. Keep the original application position on stop.
  request.deadline_ms = now + 10;
  const Admission job = Ask(a, pool, now + 1, request, QUORUMKIT_RAFT_CAPTURE_RESERVED);
  assert(mkdir("fault/quorumkit/image", 0700) == 0);
  assert(quorumkit_raft_peer_publish_capture(a, now + 2, job.ticket, first, &cut) == QUORUMKIT_RAFT_PEER_STOPPED);
  quorumkit_raft_capture_ticket_close(job.ticket);
  quorumkit_raft_snapshot_saves saves;
  assert(quorumkit_raft_peer_take_saves(a, &saves) == QUORUMKIT_RAFT_PEER_OK);
  assert(saves.count == 1 && saves.records[0].result == QUORUMKIT_RAFT_SAVE_UNCHANGED);
  assert(saves.records[0].trigger == QUORUMKIT_RAFT_PLAN_MANUAL);
  assert(saves.records[0].cut.index == edit.index && cut.index == 99);
  quorumkit_raft_diagnostics report;
  assert(quorumkit_raft_peer_diagnostics(a, &report) == QUORUMKIT_RAFT_PEER_OK);
  assert(report.stopped && report.last_update.index == edit.index && !report.log.snapshot.index);
  quorumkit_raft_peer_close(a);
  quorumkit_raft_capture_pool_close(pool);
}

static int Remove(const char* path, const struct stat* info, int kind, struct FTW* visit) {
  (void)info;
  (void)kind;
  (void)visit;
  return remove(path);
}

int main(void) {
  char path[] = "/tmp/qk-capture.XXXXXX";
  assert(mkdtemp(path) && chdir(path) == 0);
  TwoBooks();
  OpeningClocks();
  FailedPublication();
  assert(chdir("/") == 0 && nftw(path, Remove, 16, FTW_DEPTH | FTW_PHYS) == 0);
}
