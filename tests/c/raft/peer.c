#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _XOPEN_SOURCE 700
#endif

#include "quorumkit/raft/peer.h"

#include <assert.h>
#include <fcntl.h>
#include <ftw.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "quorumkit/raft/capture.h"

// A and B are enough to elect A. Leave C offline and try to answer B's
// calls in C's name. No command can reach the application until the right voter
// answers. See Raft, sections 5.2 and 5.3.
typedef quorumkit_raft_peer Peer;
typedef quorumkit_raft_peer_view View;
typedef quorumkit_raft_effect Effect;
typedef quorumkit_raft_bytes Bytes;
typedef quorumkit_raft_log_position Position;
typedef quorumkit_raft_membership Membership;
typedef quorumkit_raft_membership_read Read;
typedef quorumkit_raft_voter_change Change;
typedef quorumkit_raft_commit_position Commit;

static const Bytes empty = {0};
static const uint8_t payload[] = {'A', 0, 255};
static const Bytes command = {payload, sizeof(payload)};
static const char* const voters[] = {"a", "b", "c"};

static quorumkit_raft_peer_result Create(const char* group, const char* local, const char* directory,
                                         const char* const* names, size_t count, uint64_t now, Peer** peer) {
  const quorumkit_raft_peer_options options = {group,          local,   directory, QUORUMKIT_RAFT_BOOTSTRAP,
                                               {names, count}, "sign/1"};
  return quorumkit_raft_peer_open(&options, now, peer);
}

static quorumkit_raft_peer_result Reopen(const char* group, const char* local, const char* directory, uint64_t now,
                                         Peer** peer) {
  const quorumkit_raft_peer_options options = {group, local, directory, QUORUMKIT_RAFT_REOPEN, {0}, "sign/1"};
  return quorumkit_raft_peer_open(&options, now, peer);
}

static quorumkit_raft_peer_result Join(uint64_t now, Peer** peer) {
  const quorumkit_raft_peer_options options = {"book", "b", "learner", QUORUMKIT_RAFT_JOIN_AS_LEARNER, {0}, "sign/1"};
  return quorumkit_raft_peer_open(&options, now, peer);
}

static View Inspect(Peer* peer) {
  View view;
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  return view;
}

static quorumkit_raft_diagnostics Diagnostics(const Peer* peer) {
  quorumkit_raft_diagnostics copy;
  assert(quorumkit_raft_peer_diagnostics(peer, &copy) == QUORUMKIT_RAFT_PEER_OK);
  if (copy.has_log) {
    assert(copy.log.first_index == copy.log.snapshot.index + 1);
    assert(copy.log.snapshot.index <= copy.log.applied && copy.log.applied <= copy.log.committed);
    assert(copy.log.committed <= copy.log.tip.index);
  }
  return copy;
}

static quorumkit_raft_installations Installs(const Peer* peer) {
  quorumkit_raft_installations copy;
  assert(quorumkit_raft_peer_installations(peer, &copy) == QUORUMKIT_RAFT_PEER_OK);
  assert(copy.activated <= copy.ready && copy.ready <= copy.published);
  assert(copy.published <= copy.validated && copy.validated <= copy.offers);
  return copy;
}

static void Progress(Peer* peer, const char* group, Position last) {
  quorumkit_raft_application_progress progress;
  assert(quorumkit_raft_peer_progress(peer, &progress) == QUORUMKIT_RAFT_PEER_OK);
  assert(strcmp(progress.group, group) == 0);
  assert(progress.last_update.term == last.term && progress.last_update.index == last.index);
  const quorumkit_raft_diagnostics view = Diagnostics(peer);
  assert(view.last_update.term == last.term && view.last_update.index == last.index);
}

static void Drained(Peer* peer) {
  Effect effect;
  assert(quorumkit_raft_peer_next(peer, &effect) == QUORUMKIT_RAFT_PEER_EMPTY);
}

static Effect Take(Peer* peer, quorumkit_raft_effect_kind kind) {
  Effect effect;
  assert(quorumkit_raft_peer_next(peer, &effect) == QUORUMKIT_RAFT_PEER_OK);
  assert(effect.kind == kind);
  return effect;
}

static void* OtherThread(void* peer) {
  View view;
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_INVALID);

  quorumkit_raft_application_progress progress = {0};
  assert(quorumkit_raft_peer_progress(peer, &progress) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(!progress.group);

  quorumkit_raft_diagnostics copy = {.image_step = 99};
  assert(quorumkit_raft_peer_diagnostics(peer, &copy) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(copy.image_step == 99);
  quorumkit_raft_installations installs = {.offers = 99};
  assert(quorumkit_raft_peer_installations(peer, &installs) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(installs.offers == 99);

  quorumkit_raft_snapshot_save last = {.result = 99};
  quorumkit_raft_snapshot_saves saves = {.count = 99};
  assert(quorumkit_raft_peer_latest_save(peer, &last) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_take_saves(peer, &saves) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(last.result == 99 && saves.count == 99);
  assert(quorumkit_raft_peer_tick(peer, 5000) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_connect(peer, "missing", 1000) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_wait(peer, 5000, 0) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_step(peer, 5000) == QUORUMKIT_RAFT_PEER_INVALID);

  const char* leader;
  bool transferring;
  assert(quorumkit_raft_peer_leadership(peer, &leader, &transferring) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_transfer(peer, 5000, 1, "b") == QUORUMKIT_RAFT_PEER_INVALID);

  quorumkit_raft_quorum_read round = {0};
  assert(quorumkit_raft_peer_begin_read(peer, 5000, 1, &round) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_check_read(peer, round) == QUORUMKIT_RAFT_PEER_INVALID);

  Read read = {0};
  Change change = {0};
  Membership view_of_group = {0};
  Commit commit = {"registry", {1, 2}};
  assert(quorumkit_raft_peer_check_applied(peer, commit) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_read_membership(peer, 5000, 1, &read) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_check_membership(peer, read, &view_of_group) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_add_voter(peer, 5000, &view_of_group, "b", &change) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_check_change(peer, change, &commit) == QUORUMKIT_RAFT_PEER_INVALID);
  return NULL;
}

// Each name travels as UTF-8 in the voter list. Reject a partial name
// before the store can record a different identity from the caller's.
static void Names(void) {
  Peer* peer = NULL;
  const char* invalid[] = {"\x80", "\xc0\x80", "\xc3", "\xe0\x80\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80"};
  for (size_t i = 0; i < sizeof(invalid) / sizeof(invalid[0]); ++i) {
    const char* group[] = {"a", invalid[i]};
    assert(Create("g", "a", "names", group, 2, 0, &peer) == QUORUMKIT_RAFT_PEER_INVALID);
  }

  char full[259];
  for (size_t i = 0; i < 258; i += 2) {
    memcpy(full + i, "\xc3\xa9", 2);
  }
  full[258] = 0;
  assert(Create(full, "a", "names", voters, 1, 0, &peer) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(!peer);

  full[256] = 0;
  const char* group[] = {full, "\xe9\xb5\x9d", "\xf0\x9f\xaa\xbf"};
  assert(Create(full, full, "names", group, 3, 0, &peer) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_peer_close(peer);
  assert(Reopen(full, full, "names", 1, &peer) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_peer_close(peer);
}

// The book starts at zero. Each command adds one. The test codec
// repeats the total to fill the requested number of bytes.
static void SnapshotSizes(void) {
  const size_t limit = QUORUMKIT_RAFT_MAX_SNAPSHOT_BYTES;
  assert(limit == 64 * 1024 * 1024);
  const size_t sizes[] = {0, 1, limit - 1, limit};
  const size_t refused[] = {limit + 1, 68 * 1024 * 1024};
  uint8_t* state = malloc(refused[1]);
  assert(state);
  Peer* a = NULL;
  assert(Create("fees", "a", "sizes", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t term = Inspect(a).term;
  Position last;
  const uint8_t one = 1;
  const Bytes fee = {&one, 1};
  quorumkit_raft_snapshot_save latest = {.result = 99};
  assert(quorumkit_raft_peer_latest_save(a, &latest) == QUORUMKIT_RAFT_PEER_EMPTY && latest.result == 99);
  assert(quorumkit_raft_peer_latest_save(a, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  for (unsigned total = 0; total < 4; ++total) {
    memset(state, total, sizes[total]);
    const Bytes image = {state, sizes[total]};
    assert(quorumkit_raft_peer_snapshot(a, now, image) == QUORUMKIT_RAFT_PEER_OK);
    assert(quorumkit_raft_peer_submit(a, now, term, fee, &last) == QUORUMKIT_RAFT_PEER_OK);
    assert(Take(a, QUORUMKIT_RAFT_APPLY).bytes.data[0] == 1);
    assert(quorumkit_raft_peer_latest_save(a, &latest) == QUORUMKIT_RAFT_PEER_OK);
    assert(latest.result == QUORUMKIT_RAFT_SAVE_COMPLETE && latest.state_bytes == sizes[total]);
    assert(latest.cut.index == total + 1 && latest.cut.term == term && latest.owner_ms == now);
    assert(latest.image_bytes > latest.state_bytes && latest.elapsed_ns >= latest.publish_ns + latest.encode_ns);
    assert(quorumkit_raft_peer_snapshot(a, now, image) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
    Drained(a);
  }

  for (unsigned i = 0; i < 2; ++i) {
    const Bytes image = {state, refused[i]};
    assert(quorumkit_raft_peer_snapshot(a, now, image) == QUORUMKIT_RAFT_PEER_SNAPSHOT_TOO_LARGE);
    assert(quorumkit_raft_peer_latest_save(a, &latest) == QUORUMKIT_RAFT_PEER_OK);
    assert(latest.result == QUORUMKIT_RAFT_SAVE_TOO_LARGE && latest.state_bytes == refused[i]);
    assert(!latest.cut.index && !latest.image_bytes);
    Progress(a, "fees", last);
  }

  quorumkit_raft_snapshot_saves saves;
  assert(quorumkit_raft_peer_take_saves(a, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_take_saves(a, &saves) == QUORUMKIT_RAFT_PEER_OK);
  assert(saves.count == 6 && !saves.dropped);
  for (unsigned i = 0; i < 4; ++i) {
    assert(saves.records[i].cut.index == i + 1 && saves.records[i].state_bytes == sizes[i]);
  }
  assert(saves.records[4].state_bytes == refused[0] && saves.records[5].state_bytes == refused[1]);
  assert(quorumkit_raft_peer_take_saves(a, &saves) == QUORUMKIT_RAFT_PEER_OK && !saves.count);
  assert(quorumkit_raft_peer_submit(a, now, term, fee, &last) == QUORUMKIT_RAFT_PEER_OK);
  assert(Take(a, QUORUMKIT_RAFT_APPLY).position.index == 6);
  Drained(a);
  quorumkit_raft_peer_close(a);

  // Both later fees are above the last legal image at index 4.
  assert(Reopen("fees", "a", "sizes", now, &a) == QUORUMKIT_RAFT_PEER_OK);
  const Effect saved = Take(a, QUORUMKIT_RAFT_PREPARE_IMAGE);
  assert(quorumkit_raft_peer_latest_save(a, &latest) == QUORUMKIT_RAFT_PEER_EMPTY);
  assert(quorumkit_raft_peer_take_saves(a, &saves) == QUORUMKIT_RAFT_PEER_OK && !saves.count);
  assert(saved.bytes.size == limit && memcmp(saved.bytes.data, state, limit) == 0);
  free(state);
  assert(quorumkit_raft_peer_prepared(a, saved.ticket) == QUORUMKIT_RAFT_PEER_OK);
  assert(Take(a, QUORUMKIT_RAFT_RESTORE).position.index == 4);
  Drained(a);

  // The old suffix is on disk. Only the new election can establish its commit.
  const quorumkit_raft_diagnostics restored = Diagnostics(a);
  assert(restored.log.tip.index == 6 && restored.log.committed == 4 && restored.last_restore.index == 4);
  assert(quorumkit_raft_peer_tick(a, Inspect(a).deadline_ms) == QUORUMKIT_RAFT_PEER_OK);
  for (unsigned index = 5; index <= 6; ++index) {
    const Effect applied = Take(a, QUORUMKIT_RAFT_APPLY);
    assert(applied.position.index == index && applied.bytes.size == 1 && applied.bytes.data[0] == one);
    const quorumkit_raft_diagnostics applying = Diagnostics(a);
    assert(applying.last_update.index == index - 1 && applying.last_restore.index == 4);
  }
  Drained(a);
  Progress(a, "fees", last);
  assert(Diagnostics(a).last_restore.index == 4);
  quorumkit_raft_peer_close(a);
}

static void One(void) {
  Peer* a = NULL;
  const char* repeated[] = {"a", "a"};
  assert(Create("registry", "a", "one", repeated, 2, 0, &a) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(Create("registry", "b", "one", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(Create("registry", "a", "one", voters, 513, 0, &a) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(Create("registry", "a", "", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(!a && access("one", F_OK) != 0);

  assert(Create("registry", "a", "one", voters, 1, 10, &a) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_connect(a, NULL, 1000) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_connect(a, "missing", 0) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_connect(a, "missing", 60001) == QUORUMKIT_RAFT_PEER_INVALID);
#ifdef TEST_RAFT_TLS
  assert(quorumkit_raft_peer_connect(a, "missing", 1000) == QUORUMKIT_RAFT_PEER_CONFIG);
#else
  assert(quorumkit_raft_peer_connect(a, "missing", 1000) == QUORUMKIT_RAFT_PEER_UNAVAILABLE);
#endif

  Peer* other = NULL;
  assert(Reopen("registry", "a", "one", 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(!other);

  pthread_t worker;
  assert(pthread_create(&worker, NULL, OtherThread, a) == 0);
  assert(pthread_join(worker, NULL) == 0);
  assert(quorumkit_raft_peer_tick(a, 9) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_snapshot(a, 10, empty) == QUORUMKIT_RAFT_PEER_INVALID);

  Position position = {0};
  assert(quorumkit_raft_peer_submit(a, 10, 0, command, &position) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  const uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  const View leader = Inspect(a);
  assert(leader.leader_ready && leader.applied == 1);

  quorumkit_raft_quorum_read first, second;
  assert(quorumkit_raft_peer_begin_read(a, now, leader.term, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_begin_read(a, now, leader.term, &first) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_begin_read(a, now, leader.term, &second) == QUORUMKIT_RAFT_PEER_OK);
  assert(first.number == 1 && second.number == 2);
  assert(quorumkit_raft_peer_check_read(a, first) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_begin_read(a, now, 0, &second) == QUORUMKIT_RAFT_PEER_NOT_LEADER);

  const Bytes bad = {payload, 64 * 1024 * 1024 + 1};
  assert(quorumkit_raft_peer_submit(a, now, leader.term, bad, &position) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_submit(a, now, 0, empty, &position) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(!position.index);
  assert(quorumkit_raft_peer_submit(a, now, leader.term, empty, &position) == QUORUMKIT_RAFT_PEER_OK);
  assert(position.index == 2 && position.term == leader.term);

  View view;
  assert(quorumkit_raft_peer_inspect(a, &view) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(quorumkit_raft_peer_snapshot(a, now, command) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Effect applied = Take(a, QUORUMKIT_RAFT_APPLY);
  assert(applied.bytes.size == 0 && applied.position.index == 2);
  const Commit edit = {"registry", applied.position};
  Progress(a, "registry", (Position){0});
  assert(quorumkit_raft_peer_progress(a, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_diagnostics(a, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  const quorumkit_raft_diagnostics waiting = Diagnostics(a);
  assert(waiting.has_log && waiting.needs_drain && waiting.log.applied == 2 && !waiting.last_update.index);
  const quorumkit_raft_snapshot_policy policy = {.max_age_ms = {true, 10}, .min_gap = 1};
  quorumkit_raft_snapshot_advice check = {.applied = 99};
  const uint8_t routine = QUORUMKIT_RAFT_SNAPSHOT_ROUTINE;
  assert(quorumkit_raft_peer_plan_snapshot(a, now, &policy, routine, &check) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(check.applied == 99 && !Diagnostics(a).last_update.index);
  assert(quorumkit_raft_peer_check_applied(a, edit) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(quorumkit_raft_peer_check_read(a, second) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Drained(a);
  Progress(a, "registry", edit.position);

  // The no-op and the empty command each use a 24-byte header. Only
  // the command starts the age clock. A future check cannot fire it.
  assert(quorumkit_raft_peer_plan_snapshot(a, now + 9, &policy, routine, &check) == QUORUMKIT_RAFT_PEER_OK);
  assert(check.decision.action == QUORUMKIT_RAFT_PLAN_WAIT && check.decision.deadline_ms == now + 10);
  assert(check.has_bytes && check.applied_bytes == 48 && !check.waiting_bytes && check.applied == 2);
  assert(check.has_oldest && check.oldest_ms == now && check.latest_change == 2);
  assert(quorumkit_raft_peer_plan_snapshot(a, now + 10, &policy, routine, &check) == QUORUMKIT_RAFT_PEER_OK);
  assert(check.decision.action == QUORUMKIT_RAFT_PLAN_AGE && !check.decision.deadline_ms);
  assert(quorumkit_raft_peer_plan_snapshot(a, now, &policy, 255, &check) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(check.decision.action == QUORUMKIT_RAFT_PLAN_AGE && !check.snapshot.index);
  assert(quorumkit_raft_peer_check_read(a, second) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_read(a, second) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_check_applied(a, edit) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_applied(a, (Commit){NULL, position}) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_check_applied(a, (Commit){"fees", position}) == QUORUMKIT_RAFT_PEER_INVALID);

  assert(quorumkit_raft_peer_snapshot(a, now, command) == QUORUMKIT_RAFT_PEER_OK);
  const quorumkit_raft_diagnostics saved = Diagnostics(a);
  assert(saved.has_log && !saved.stopped && !saved.needs_drain && saved.log.snapshot.index == 2);
  assert(saved.log.tip.index == 2 && saved.log.first_index == 3 && !saved.last_restore.index);
  assert(quorumkit_raft_peer_plan_snapshot(a, now, &policy, routine, &check) == QUORUMKIT_RAFT_PEER_OK);
  assert(check.decision.action == QUORUMKIT_RAFT_PLAN_UNCHANGED && check.snapshot.index == 2);
  assert(!check.has_oldest && !check.latest_change && !check.applied_bytes);
  quorumkit_raft_peer_close(a);
  assert(!waiting.log.snapshot.index && !waiting.last_update.index);
  assert(Reopen("registry", "b", "one", 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(Reopen("other", "a", "one", 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(Create("registry", "a", "one", voters, 1, 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(!other);

  assert(Reopen("registry", "a", "one", 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  Effect candidate = Take(a, QUORUMKIT_RAFT_PREPARE_IMAGE);
  assert(candidate.bytes.size == sizeof(payload) && memcmp(candidate.bytes.data, payload, sizeof(payload)) == 0);
  Progress(a, "registry", (Position){0});
  assert(quorumkit_raft_peer_prepared(a, candidate.ticket) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_prepared(a, candidate.ticket) == QUORUMKIT_RAFT_PEER_INVALID);
  Effect loaded = Take(a, QUORUMKIT_RAFT_RESTORE);
  Progress(a, "registry", (Position){0});
  assert(quorumkit_raft_peer_connect(a, "missing", 1000) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(quorumkit_raft_peer_check_applied(a, edit) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Drained(a);
  assert(quorumkit_raft_peer_check_applied(a, edit) == QUORUMKIT_RAFT_PEER_OK);
  assert(loaded.position.index == 2 && !loaded.bytes.size);
  assert(Inspect(a).applied == 2);
  Progress(a, "registry", loaded.position);

  const uint64_t later = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, later) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_begin_read(a, later, Inspect(a).term, &second) == QUORUMKIT_RAFT_PEER_OK);
  assert(first.number == second.number && first.instance != second.instance);
  assert(quorumkit_raft_peer_check_read(a, first) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_check_read(a, second) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_peer_close(a);

  assert(truncate("one/quorumkit/identity.v1", 2) == 0);
  assert(Reopen("registry", "a", "one", 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(!other);
}

// Turn the snapshot's destination into a directory. A failed publication
// must stop the peer even if it already applied the edit.
static void FailedSave(void) {
  Peer* a;
  assert(Create("registry", "a", "fault", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_OK);

  // Fill the report before writing the fee. Even a dropped final event
  // must leave its result available to the caller after STOPPED.
  for (size_t i = 0; i < QUORUMKIT_RAFT_SAVE_CAPACITY + 2; ++i) {
    assert(quorumkit_raft_peer_snapshot(a, 0, empty) == QUORUMKIT_RAFT_PEER_INVALID);
  }
  const uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);

  Position position;
  assert(quorumkit_raft_peer_submit(a, now, Inspect(a).term, command, &position) == QUORUMKIT_RAFT_PEER_OK);
  Take(a, QUORUMKIT_RAFT_APPLY);
  Drained(a);

  assert(mkdir("fault/quorumkit/image", 0700) == 0);
  assert(quorumkit_raft_peer_snapshot(a, now, command) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_STOPPED);
  Effect effect;
  assert(quorumkit_raft_peer_next(a, &effect) == QUORUMKIT_RAFT_PEER_STOPPED);
  Progress(a, "registry", position);
  const quorumkit_raft_diagnostics failed = Diagnostics(a);
  assert(failed.stopped && failed.has_log && !failed.log.snapshot.index && failed.log.applied == position.index);

  quorumkit_raft_snapshot_saves saves;
  assert(quorumkit_raft_peer_take_saves(a, &saves) == QUORUMKIT_RAFT_PEER_OK);
  assert(saves.count == QUORUMKIT_RAFT_SAVE_CAPACITY && saves.dropped == 3);
  for (size_t i = 0; i < saves.count; ++i) assert(saves.records[i].result == QUORUMKIT_RAFT_SAVE_REFUSED);
  assert(quorumkit_raft_peer_take_saves(a, &saves) == QUORUMKIT_RAFT_PEER_OK && !saves.count && !saves.dropped);

  quorumkit_raft_snapshot_save latest;
  assert(quorumkit_raft_peer_latest_save(a, &latest) == QUORUMKIT_RAFT_PEER_OK);
  assert(latest.result == QUORUMKIT_RAFT_SAVE_UNCHANGED && latest.cut.index == position.index);
  quorumkit_raft_peer_close(a);
}

// Stop at activation and at each of the two fees above the cut. The
// position moves only when the host asks for the next effect.
static void StopAboveCut(void) {
  Peer* a;
  assert(Create("fees", "a", "fees", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t term = Inspect(a).term;
  const uint8_t fees[] = {7, 2, 1};
  Position edits[3];
  for (int i = 0; i < 3; ++i) {
    const Bytes bytes = {fees + i, 1};
    assert(quorumkit_raft_peer_submit(a, now, term, bytes, &edits[i]) == QUORUMKIT_RAFT_PEER_OK);
    assert(Take(a, QUORUMKIT_RAFT_APPLY).position.index == edits[i].index);
    Drained(a);
    if (i == 0) assert(quorumkit_raft_peer_snapshot(a, now, bytes) == QUORUMKIT_RAFT_PEER_OK);
  }
  quorumkit_raft_peer_close(a);

  for (int stop = 0; stop <= 3; ++stop) {
    assert(Reopen("fees", "a", "fees", 0, &a) == QUORUMKIT_RAFT_PEER_OK);
    const Effect image = Take(a, QUORUMKIT_RAFT_PREPARE_IMAGE);
    assert(image.bytes.size == 1 && image.bytes.data[0] == 7);
    assert(quorumkit_raft_peer_prepared(a, image.ticket) == QUORUMKIT_RAFT_PEER_OK);
    assert(Take(a, QUORUMKIT_RAFT_RESTORE).position.index == edits[0].index);
    if (stop > 0) {
      Drained(a);
      assert(quorumkit_raft_peer_tick(a, Inspect(a).deadline_ms) == QUORUMKIT_RAFT_PEER_OK);
      for (int i = 1; i <= stop && i < 3; ++i) {
        const Effect fee = Take(a, QUORUMKIT_RAFT_APPLY);
        assert(fee.position.index == edits[i].index && fee.position.term == term);
        assert(fee.bytes.size == 1 && fee.bytes.data[0] == fees[i]);
      }
      if (stop == 3) Drained(a);
    }

    Progress(a, "fees", stop ? edits[stop - 1] : (Position){0});
    const quorumkit_raft_diagnostics view = Diagnostics(a);
    assert(view.last_restore.index == (stop ? edits[0].index : 0));
    assert(view.needs_drain == (stop < 3));
    quorumkit_raft_peer_close(a);
  }
}

// The next election commits two commands from the previous term together.
// Stop in the second callback. Only the first update has finished.
static void FailedReplay(void) {
  Peer* a;
  assert(Create("fees", "a", "batch", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t term = Inspect(a).term;

  Position edits[2];
  for (int i = 0; i < 2; ++i) {
    assert(quorumkit_raft_peer_submit(a, now, term, command, &edits[i]) == QUORUMKIT_RAFT_PEER_OK);
    Take(a, QUORUMKIT_RAFT_APPLY);
    Drained(a);
  }
  quorumkit_raft_peer_close(a);

  assert(Reopen("fees", "a", "batch", 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_tick(a, Inspect(a).deadline_ms) == QUORUMKIT_RAFT_PEER_OK);
  assert(Take(a, QUORUMKIT_RAFT_APPLY).position.index == edits[0].index);
  Progress(a, "fees", (Position){0});
  assert(Take(a, QUORUMKIT_RAFT_APPLY).position.index == edits[1].index);
  Progress(a, "fees", edits[0]);
  quorumkit_raft_peer_close(a);
}

typedef struct {
  quorumkit_raft_ticket ticket;
  uint8_t* data;
  size_t size;
} Call;

static Call ToB(Peer* a, uint64_t now) {
  Effect b = Take(a, QUORUMKIT_RAFT_SEND);
  Effect c = Take(a, QUORUMKIT_RAFT_SEND);
  Drained(a);
  assert(strcmp(b.destination, "b") == 0 && strcmp(c.destination, "c") == 0);
  assert(b.ticket.number != c.ticket.number);

  // Completing C's call ends the borrow of B's outgoing bytes. Give
  // the transport its own copy before reporting the timeout.
  uint8_t* copy = malloc(b.bytes.size);
  assert(copy);
  memcpy(copy, b.bytes.data, b.bytes.size);

  assert(quorumkit_raft_peer_complete(a, now, "c", c.ticket, empty) == QUORUMKIT_RAFT_PEER_OK);
  return (Call){b.ticket, copy, b.bytes.size};
}

static Bytes Reply(Peer* peer) {
  Bytes reply = {0};
  assert(quorumkit_raft_peer_take_reply(peer, &reply) == QUORUMKIT_RAFT_PEER_OK);
  assert(reply.size);

  Bytes duplicate = {0};
  assert(quorumkit_raft_peer_take_reply(peer, &duplicate) == QUORUMKIT_RAFT_PEER_EMPTY);
  assert(!duplicate.data && !duplicate.size);
  return reply;
}

static void Deliver(Peer* b, uint64_t now, Call call) {
  Bytes request = {call.data, call.size};
  const View before = Inspect(b);
  assert(quorumkit_raft_peer_deliver(b, now, "c", request) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(Inspect(b).term == before.term);
  assert(quorumkit_raft_peer_deliver(b, now, "a", request) == QUORUMKIT_RAFT_PEER_OK);
  free(call.data);
}

static void Exchange(Peer* a, Peer* b, uint64_t now) {
  Call call = ToB(a, now);
  Deliver(b, now, call);
  Drained(b);
  Bytes reply = Reply(b);
  assert(quorumkit_raft_peer_complete(a, now, "c", call.ticket, reply) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_complete(a, now, "b", call.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
}

static void Three(void) {
  Peer *a, *b;
  assert(Create("registry", "a", "a", voters, 3, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  assert(Create("registry", "b", "b", voters, 3, 0, &b) == QUORUMKIT_RAFT_PEER_OK);
  Bytes none = {0};
  assert(quorumkit_raft_peer_deliver(b, 0, "a", empty) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_take_reply(b, &none) == QUORUMKIT_RAFT_PEER_EMPTY);

  uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  Call old = ToB(a, now);
  Deliver(b, now, old);
  Bytes late = Reply(b);
  quorumkit_raft_peer_close(a);

  assert(Reopen("registry", "a", "a", now, &a) == QUORUMKIT_RAFT_PEER_OK);
  now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  Call call = ToB(a, now);
  assert(old.ticket.number == call.ticket.number && old.ticket.instance != call.ticket.instance);
  assert(quorumkit_raft_peer_complete(a, now, "b", old.ticket, late) == QUORUMKIT_RAFT_PEER_INVALID);
  Drained(a);

  Deliver(b, now, call);
  Bytes yes = Reply(b);
  assert(quorumkit_raft_peer_complete(a, now, "b", call.ticket, yes) == QUORUMKIT_RAFT_PEER_OK);
  Exchange(a, b, now);
  Exchange(a, b, now);
  View leader = Inspect(a);
  assert(leader.leader_ready);

  quorumkit_raft_write* write;
  assert(quorumkit_raft_peer_queue_write(a, leader.term, now + 10, command, &write) == QUORUMKIT_RAFT_PEER_OK);
  Position position;
  assert(quorumkit_raft_peer_start_write(a, now, write, &position) == QUORUMKIT_RAFT_PEER_OK);

  // The proposal is on A's disk. Only a reply from B can commit it.
  Commit result = {0};
  Call payment = ToB(a, now);
  assert(quorumkit_raft_peer_check_write(a, now, write, &result) == QUORUMKIT_RAFT_PEER_PENDING);
  assert(quorumkit_raft_peer_check_write(b, now, write, &result) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(!result.group);
  Deliver(b, now, payment);
  Drained(b);
  Bytes ack = Reply(b);
  assert(quorumkit_raft_peer_complete(a, now, "b", payment.ticket, ack) == QUORUMKIT_RAFT_PEER_OK);
  Effect applied = Take(a, QUORUMKIT_RAFT_APPLY);
  Drained(a);
  assert(applied.position.index == position.index && applied.position.term == position.term);
  assert(applied.bytes.size == sizeof(payload) && memcmp(applied.bytes.data, payload, sizeof(payload)) == 0);
  assert(Inspect(b).applied < position.index);
  assert(quorumkit_raft_peer_check_write(a, now, write, &result) == QUORUMKIT_RAFT_PEER_OK);
  assert(strcmp(result.group, "registry") == 0 && result.position.term == position.term);
  assert(result.position.index == position.index);
  quorumkit_raft_write_close(write);

  const Commit edit = {"registry", applied.position};
  assert(quorumkit_raft_peer_check_applied(a, edit) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_applied(b, edit) == QUORUMKIT_RAFT_PEER_PENDING);

  // The next heartbeat tells B which entries to apply, even after a crash.
  quorumkit_raft_peer_close(b);
  assert(Reopen("registry", "b", "b", now, &b) == QUORUMKIT_RAFT_PEER_OK);
  now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  call = ToB(a, now);
  Deliver(b, now, call);
  // Taking APPLY begins the callback. Asking for the next effect is
  // the first evidence that the application finished successfully.
  assert(quorumkit_raft_peer_take_reply(b, &none) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  applied = Take(b, QUORUMKIT_RAFT_APPLY);
  assert(quorumkit_raft_peer_take_reply(b, &none) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(!none.data && !none.size);
  assert(quorumkit_raft_peer_check_applied(b, edit) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Drained(b);
  assert(quorumkit_raft_peer_tick(b, now) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Bytes reply = Reply(b);
  assert(quorumkit_raft_peer_check_applied(b, edit) == QUORUMKIT_RAFT_PEER_OK);
  assert(applied.position.index == position.index && applied.position.term == position.term);
  assert(applied.bytes.size == sizeof(payload) && memcmp(applied.bytes.data, payload, sizeof(payload)) == 0);
  assert(quorumkit_raft_peer_complete(a, now, "b", call.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_complete(a, now, "b", call.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
  Drained(a);

  quorumkit_raft_peer_close(b);
  quorumkit_raft_peer_close(a);
}

static void Round(Peer* a, Peer* b, uint64_t now) {
  Effect send = Take(a, QUORUMKIT_RAFT_SEND);
  Drained(a);
  assert(strcmp(send.destination, "b") == 0);

  assert(quorumkit_raft_peer_deliver(b, now, "a", send.bytes) == QUORUMKIT_RAFT_PEER_OK);
  Drained(b);
  Bytes reply = Reply(b);
  assert(quorumkit_raft_peer_complete(a, now, "b", send.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
  Drained(a);
}

// Fail the first publication after the host checks the candidate. Keep
// the last complete log view and stop before giving A a reply.
static void FailInstall(Peer* b, uint64_t now, Bytes packet, Position cut) {
  assert(quorumkit_raft_peer_deliver(b, now, "a", packet) == QUORUMKIT_RAFT_PEER_OK);
  const Effect image = Take(b, QUORUMKIT_RAFT_PREPARE_IMAGE);
  assert(mkdir("target/quorumkit/image", 0700) == 0);
  assert(quorumkit_raft_peer_prepared(b, image.ticket) == QUORUMKIT_RAFT_PEER_STOPPED);

  const quorumkit_raft_diagnostics failed = Diagnostics(b);
  assert(failed.stopped && failed.image_step == QUORUMKIT_RAFT_IMAGE_INSTALL_FAILED);
  assert(failed.image.index == cut.index && failed.image.term == cut.term);
  assert(failed.has_log && !failed.log.snapshot.index && !failed.last_restore.index);
  const quorumkit_raft_installations write = Installs(b);
  assert(write.offers == 1 && write.validated == 1 && !write.published);
  assert(write.outcome == QUORUMKIT_RAFT_OFFER_FAILED && write.publication == QUORUMKIT_RAFT_INSTALL_UNCHANGED);
  assert(write.cut.index == cut.index && write.first_index == 1 && write.suffix == QUORUMKIT_RAFT_SUFFIX_DISCARD);
  assert(write.through == QUORUMKIT_RAFT_EDIT_NONE);
  Bytes reply = {0};
  assert(quorumkit_raft_peer_take_reply(b, &reply) == QUORUMKIT_RAFT_PEER_STOPPED);
}

// A is still waiting for the original install reply. Leave the suffix
// available until the alarm. No reservation or save starts before then.
static void WaitForReplay(Peer* a, uint64_t now) {
  const quorumkit_raft_capture_limits limits = {1, 1 << 20, 1 << 20, 4096, 0, 0};
  quorumkit_raft_capture_pool* pool;
  assert(quorumkit_raft_capture_pool_open(&limits, &pool) == QUORUMKIT_RAFT_PEER_OK);
  const quorumkit_raft_capture_request request = {.policy = {.max_log_entries = {true, 1}, .min_gap = 1},
                                                  .check = QUORUMKIT_RAFT_SNAPSHOT_ROUTINE,
                                                  .max_state_bytes = 8,
                                                  .host_bytes = 256,
                                                  .block_bytes = 4096,
                                                  .deadline_ms = now + 100,
                                                  .has_free_bytes = true,
                                                  .free_bytes = 1 << 20,
                                                  .has_grace = true,
                                                  .grace = {50, 4096}};
  quorumkit_raft_capture_admission job;
  assert(quorumkit_raft_peer_reserve_capture(a, pool, now, &request, &job) == QUORUMKIT_RAFT_PEER_OK);
  assert(job.outcome == QUORUMKIT_RAFT_CAPTURE_REPLAY && !job.ticket && job.retry_ms == now + 50);
  assert(quorumkit_raft_peer_reserve_capture(a, pool, now + 50, &request, &job) == QUORUMKIT_RAFT_PEER_OK);
  assert(job.outcome == QUORUMKIT_RAFT_CAPTURE_RESERVED && job.index == 3);
  quorumkit_raft_capture_ticket_close(job.ticket);
  quorumkit_raft_capture_pool_close(pool);
}

// Stop in RESTORE before returning the install reply. The new owner
// must load the image again and cannot release the previous owner's reply.
static void StopDuringRestore(void) {
  Peer *a, *b;
  assert(Create("snapshot", "a", "source", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_transfer_pool* pool = NULL;
  quorumkit_raft_transfer_limits limits = {1, 204 << 20, 1, 500, true};
  assert(quorumkit_raft_transfer_pool_open(&limits, &pool) == QUORUMKIT_RAFT_PEER_INVALID && !pool);
  limits.packet_copies = 2;
  assert(quorumkit_raft_transfer_pool_open(&limits, &pool) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_share_snapshot_transfers(a, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_share_snapshot_transfers(a, pool) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_share_snapshot_transfers(a, pool) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_share_snapshot_installs(a, pool) == QUORUMKIT_RAFT_PEER_INVALID);
  quorumkit_raft_transfer_pool_close(pool);

  uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t term = Inspect(a).term;
  Position edit;
  assert(quorumkit_raft_peer_submit(a, now, term, command, &edit) == QUORUMKIT_RAFT_PEER_OK);
  Take(a, QUORUMKIT_RAFT_APPLY);
  Drained(a);
  assert(quorumkit_raft_peer_snapshot(a, now, command) == QUORUMKIT_RAFT_PEER_OK);

  Position later;
  assert(quorumkit_raft_peer_submit(a, now, term, command, &later) == QUORUMKIT_RAFT_PEER_OK);
  assert(Take(a, QUORUMKIT_RAFT_APPLY).position.index == 3);
  Drained(a);

  const quorumkit_raft_peer_options learner = {"snapshot", "b",     "target", QUORUMKIT_RAFT_JOIN_AS_LEARNER,
                                               {0},        "sign/1"};
  assert(quorumkit_raft_peer_open(&learner, now, &b) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_transfer_pool_open(&limits, &pool) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_share_snapshot_installs(b, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_share_snapshot_installs(b, pool) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_share_snapshot_installs(b, pool) == QUORUMKIT_RAFT_PEER_INVALID);
  quorumkit_raft_transfer_usage use = {.jobs = 99};
  assert(quorumkit_raft_transfer_pool_read(NULL, &use) == QUORUMKIT_RAFT_PEER_INVALID && use.jobs == 99);
  assert(quorumkit_raft_transfer_pool_read(pool, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_transfer_pool_read(pool, &use) == QUORUMKIT_RAFT_PEER_OK);
  assert(!use.jobs && !use.bytes && !use.waiting && !use.peak_jobs && !use.peak_bytes);

  Read read;
  Membership current;
  Change add;
  assert(quorumkit_raft_peer_read_membership(a, now, term, &read) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_membership(a, read, &current) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_add_voter(a, now, &current, "b", &add) == QUORUMKIT_RAFT_PEER_OK);
  Round(a, b, now);

  now += 100;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_snapshot_transfers traffic = {.encoded = 99};
  assert(quorumkit_raft_peer_snapshot_transfers(NULL, &traffic) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_snapshot_transfers(a, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(traffic.encoded == 99);
  assert(quorumkit_raft_peer_snapshot_transfers(a, &traffic) == QUORUMKIT_RAFT_PEER_OK);
  assert(traffic.encoded == 1 && traffic.outstanding == 1 && traffic.latest.index == edit.index);
  assert(!traffic.saturated && !traffic.retries && !traffic.paced && !traffic.replies);

  // The observation did not release the packet or spend its ticket.
  const Effect send = Take(a, QUORUMKIT_RAFT_SEND);
  assert(send.bytes.size == traffic.request_bytes && send.bytes.size == traffic.peak_request_bytes);
  quorumkit_raft_transfer_hold* hold = NULL;
  quorumkit_raft_ticket stale = send.ticket;
  ++stale.number;
  assert(quorumkit_raft_peer_hold_transfer(a, stale, &hold) == QUORUMKIT_RAFT_PEER_INVALID && !hold);
  assert(quorumkit_raft_peer_hold_transfer(a, send.ticket, &hold) == QUORUMKIT_RAFT_PEER_OK && hold);
  Drained(a);
  quorumkit_raft_transfer_hold* duplicate = NULL;
  assert(quorumkit_raft_peer_hold_transfer(a, send.ticket, &duplicate) == QUORUMKIT_RAFT_PEER_INVALID && !duplicate);
  FailInstall(b, now, send.bytes, edit);
  quorumkit_raft_peer_close(b);
  // Publication failed. The private copy is gone. The route took 31
  // bytes for three counted names, the method and the term.
  assert(quorumkit_raft_transfer_pool_read(pool, &use) == QUORUMKIT_RAFT_PEER_OK);
  assert(!use.jobs && !use.bytes && !use.waiting && use.peak_jobs == 1);
  assert(use.peak_bytes == 3 * send.bytes.size - 31);
  quorumkit_raft_transfer_pool_close(pool);
  assert(rmdir("target/quorumkit/image") == 0);

  assert(Reopen("snapshot", "b", "target", now, &b) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_deliver(b, now, "a", send.bytes) == QUORUMKIT_RAFT_PEER_OK);
  Bytes reply = {0};
  assert(quorumkit_raft_peer_take_reply(b, &reply) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  const quorumkit_raft_diagnostics offered = Diagnostics(b);
  assert(offered.has_log && offered.image_step == QUORUMKIT_RAFT_IMAGE_CHECK_INSTALL);
  assert(offered.needs_drain && !offered.log.snapshot.index && offered.image.index == edit.index);
  assert(quorumkit_raft_peer_installations(b, NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  const quorumkit_raft_installations checking = Installs(b);
  assert(checking.offers == 1 && checking.outcome == QUORUMKIT_RAFT_OFFER_CHECKING && !checking.validated);
  assert(checking.latest.index == edit.index && checking.latest.term == term && !checking.first_index);
  const Effect candidate = Take(b, QUORUMKIT_RAFT_PREPARE_IMAGE);
  assert(candidate.position.index == edit.index && candidate.bytes.size == command.size);
  assert(memcmp(candidate.bytes.data, command.data, command.size) == 0);
  assert(quorumkit_raft_peer_take_reply(b, &reply) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(quorumkit_raft_peer_prepared(b, send.ticket) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(Diagnostics(b).image_step == QUORUMKIT_RAFT_IMAGE_CHECK_INSTALL);
  assert(quorumkit_raft_peer_prepared(b, candidate.ticket) == QUORUMKIT_RAFT_PEER_OK);
  assert(Take(b, QUORUMKIT_RAFT_RESTORE).position.index == edit.index);
  const quorumkit_raft_diagnostics published = Diagnostics(b);
  assert(published.log.snapshot.index == edit.index && published.log.applied == edit.index);
  assert(published.image_step == QUORUMKIT_RAFT_IMAGE_ACTIVATE_INSTALL && !published.last_restore.index);
  const quorumkit_raft_installations ready = Installs(b);
  assert(ready.outcome == QUORUMKIT_RAFT_OFFER_READY && ready.publication == QUORUMKIT_RAFT_INSTALL_PUBLISHED);
  assert(ready.through == QUORUMKIT_RAFT_EDIT_LOAD_RETURNED && ready.ready == 1 && !ready.activated);
  assert(ready.cut.index == edit.index && ready.published == 1 && !ready.reopened);
  assert(quorumkit_raft_peer_take_reply(b, &reply) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(!reply.data && !reply.size);
  Progress(b, "snapshot", (Position){0});
  quorumkit_raft_peer_close(b);

  assert(Reopen("snapshot", "b", "target", now, &b) == QUORUMKIT_RAFT_PEER_OK);
  const quorumkit_raft_diagnostics opening = Diagnostics(b);
  assert(!opening.has_log && opening.image_step == QUORUMKIT_RAFT_IMAGE_CHECK_REOPEN);
  assert(opening.image.index == edit.index && !opening.last_restore.index);
  const Effect reopened = Take(b, QUORUMKIT_RAFT_PREPARE_IMAGE);
  assert(quorumkit_raft_peer_prepared(b, candidate.ticket) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_prepared(b, reopened.ticket) == QUORUMKIT_RAFT_PEER_OK);
  assert(Diagnostics(b).image_step == QUORUMKIT_RAFT_IMAGE_ACTIVATE_REOPEN);
  assert(Take(b, QUORUMKIT_RAFT_RESTORE).position.index == edit.index);
  assert(!Diagnostics(b).last_restore.index && !Installs(b).reopened);
  Drained(b);
  Progress(b, "snapshot", edit);
  assert(Installs(b).reopened == 1 && !Installs(b).offers);
  const quorumkit_raft_diagnostics active = Diagnostics(b);
  assert(active.has_log && !active.needs_drain && active.last_restore.index == edit.index);
  assert(active.image_step == QUORUMKIT_RAFT_IMAGE_IDLE && !active.image.index);
  assert(quorumkit_raft_peer_take_reply(b, &reply) == QUORUMKIT_RAFT_PEER_EMPTY);
  assert(quorumkit_raft_peer_deliver(b, now, "a", send.bytes) == QUORUMKIT_RAFT_PEER_OK);
  Drained(b);  // Already covered. Do not restore a third time.
  const quorumkit_raft_installations retry = Installs(b);
  assert(retry.offers == 1 && retry.covered == 1 && retry.outcome == QUORUMKIT_RAFT_OFFER_COVERED);
  assert(retry.reopened == 1 && !retry.activated && !retry.validated && !retry.cut.index);
  assert(retry.image_bytes == ready.image_bytes && retry.image_bytes > command.size);
  assert(Reply(b).size);
  WaitForReplay(a, now);
  quorumkit_raft_peer_close(b);
  quorumkit_raft_peer_close(a);
  quorumkit_raft_transfer_hold_close(hold);

  // On a new open, an unreadable log marker leaves no driver view.
  assert(truncate("target/quorumkit/log/log_meta", 1) == 0);
  assert(Reopen("snapshot", "b", "target", now, &b) == QUORUMKIT_RAFT_PEER_OK);
  const Effect damaged = Take(b, QUORUMKIT_RAFT_PREPARE_IMAGE);
  assert(quorumkit_raft_peer_prepared(b, damaged.ticket) == QUORUMKIT_RAFT_PEER_STOPPED);
  const quorumkit_raft_diagnostics failed = Diagnostics(b);
  assert(failed.stopped && !failed.has_log && failed.image_step == QUORUMKIT_RAFT_IMAGE_REOPEN_FAILED);
  assert(failed.image.index == edit.index && !failed.last_restore.index && !failed.last_update.index);
  quorumkit_raft_peer_close(b);
}

// Bob asks to read after the heartbeat left. Its late reply says nothing
// about leadership during Bob's call. Only the next probe can count.
static void FreshRead(Peer* a, Peer* b, uint64_t* now, uint64_t term) {
  *now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, *now) == QUORUMKIT_RAFT_PEER_OK);
  Effect old = Take(a, QUORUMKIT_RAFT_SEND);
  Drained(a);
  assert(quorumkit_raft_peer_deliver(b, *now, "a", old.bytes) == QUORUMKIT_RAFT_PEER_OK);
  Drained(b);
  Bytes reply = Reply(b);

  quorumkit_raft_quorum_read read;
  assert(quorumkit_raft_peer_begin_read(a, *now, term, &read) == QUORUMKIT_RAFT_PEER_OK);
  Drained(a);
  assert(quorumkit_raft_peer_check_read(b, read) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_complete(a, *now, "b", old.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
  Drained(a);
  assert(quorumkit_raft_peer_check_read(a, read) == QUORUMKIT_RAFT_PEER_PENDING);

  const uint64_t applied = Inspect(a).applied;
  *now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, *now) == QUORUMKIT_RAFT_PEER_OK);
  Round(a, b, *now);
  assert(quorumkit_raft_peer_check_read(a, read) == QUORUMKIT_RAFT_PEER_OK);
  assert(Inspect(a).applied == applied);
}

// A removed B from the group. Only the operator can retire B's disk.
// Keep the old identity for inspection and refuse to serve it again.
static void Retire(Peer* a, Peer* b, uint64_t now, uint64_t term) {
  Read read;
  Membership current;
  assert(quorumkit_raft_peer_read_membership(a, now, term, &read) == QUORUMKIT_RAFT_PEER_OK);
  Drained(a);
  assert(quorumkit_raft_peer_check_membership(a, read, &current) == QUORUMKIT_RAFT_PEER_OK);
  assert(current.configuration_index == 5 && current.voters.count == 1);
  assert(quorumkit_raft_peer_retire("b", "learner", NULL) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_retire("a", "leader", &current) == QUORUMKIT_RAFT_PEER_STALE);
  assert(quorumkit_raft_peer_retire("b", "learner", &current) == QUORUMKIT_RAFT_PEER_STOPPED);
  quorumkit_raft_peer_close(b);

  // B lost power partway through the next record. Retirement must leave
  // that evidence alone, even when the leader sends a stale view.
  const char* segment = "learner/quorumkit/log/log_inprogress_00000000000000000001";
  const int tail = open(segment, O_RDWR | O_APPEND | O_NOFOLLOW);
  const uint8_t byte = 42;
  assert(tail >= 0 && write(tail, &byte, 1) == 1);

  struct stat torn, checked;
  assert(fstat(tail, &torn) == 0);

  // An old list can omit B too. The joint entry is already on B's disk.
  Membership old = current;
  old.configuration_index = 1;
  assert(quorumkit_raft_peer_retire("b", "learner", &old) == QUORUMKIT_RAFT_PEER_STALE);
  assert(fstat(tail, &checked) == 0 && checked.st_size == torn.st_size);

  old = current;
  old.old_voters = (quorumkit_raft_peer_names){voters, 2};
  assert(quorumkit_raft_peer_retire("b", "learner", &old) == QUORUMKIT_RAFT_PEER_STALE);
  old = current;
  old.target = (quorumkit_raft_peer_names){voters, 2};
  assert(quorumkit_raft_peer_retire("b", "learner", &old) == QUORUMKIT_RAFT_PEER_STALE);

  Membership other = current;
  other.group = "other";
  assert(quorumkit_raft_peer_retire("b", "learner", &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(quorumkit_raft_peer_retire("c", "learner", &current) == QUORUMKIT_RAFT_PEER_STOPPED);

  // A real reopen repairs the short write. Tear it again before the
  // successful retirement and check that the last byte survives.
  assert(Reopen("book", "b", "learner", now, &b) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_peer_close(b);
  assert(fstat(tail, &checked) == 0 && checked.st_size == torn.st_size - 1);
  assert(write(tail, &byte, 1) == 1);

  // Lose the first reply and retry. Reopening and bootstrapping both fail.
  const char* active = "learner/quorumkit/identity.v1";
  const char* retired = "learner/quorumkit/retired.v1";
  const int identity = open(active, O_RDONLY | O_NOFOLLOW);
  assert(identity >= 0);
  assert(quorumkit_raft_peer_retire("b", "learner", &current) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_retire("b", "learner", &current) == QUORUMKIT_RAFT_PEER_OK);

  // Keep the original segment open through recovery and retirement.
  // Check both its last byte and the file that still has its name.
  uint8_t last;
  assert(pread(tail, &last, 1, torn.st_size - 1) == 1 && last == byte);
  assert(stat(segment, &checked) == 0 && checked.st_size == torn.st_size);
  assert(checked.st_dev == torn.st_dev && checked.st_ino == torn.st_ino);
  assert(close(tail) == 0);

  b = NULL;
  assert(Reopen("book", "b", "learner", now, &b) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(Join(now, &b) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(Create("book", "b", "learner", voters, 2, now, &b) == QUORUMKIT_RAFT_PEER_STOPPED);

  // link fails if the old name still exists. Restoring that name for
  // the same identity cannot undo the retirement.
  assert(link(retired, active) == 0);
  struct stat before, after;
  assert(fstat(identity, &before) == 0 && stat(active, &after) == 0);
  assert(before.st_dev == after.st_dev && before.st_ino == after.st_ino);
  assert(close(identity) == 0);

  assert(Reopen("book", "b", "learner", now, &b) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(quorumkit_raft_peer_retire("b", "learner", &current) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(!b);
}

// Alice and Bob each ask to add B. Bob reaches the owner just as Alice's
// catch-up expires. Only Bob can get the position of the final entry.
static void Resize(void) {
  Peer *a, *b;
  assert(Create("book", "a", "leader", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  assert(Join(0, &b) == QUORUMKIT_RAFT_PEER_OK);

  Read read = {0};
  const uint64_t initial = Inspect(b).term;
  assert(quorumkit_raft_peer_tick(b, 3000) == QUORUMKIT_RAFT_PEER_OK);
  Drained(b);
  assert(!Inspect(b).leader_ready && Inspect(b).term == initial);
  assert(quorumkit_raft_peer_read_membership(b, 3000, 1, &read) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  quorumkit_raft_peer_close(b);
  assert(Reopen("book", "b", "learner", 3000, &b) == QUORUMKIT_RAFT_PEER_OK);

  uint64_t now = 3000;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t term = Inspect(a).term;
  assert(quorumkit_raft_peer_read_membership(a, now, term - 1, &read) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(!read.number);
  assert(quorumkit_raft_peer_read_membership(a, now, term, &read) == QUORUMKIT_RAFT_PEER_OK);

  Membership start;
  assert(quorumkit_raft_peer_check_membership(b, read, &start) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_check_membership(a, read, &start) == QUORUMKIT_RAFT_PEER_OK);
  assert(start.applied == 1 && start.term == term && !start.configuration_index);
  assert(start.voters.count == 1 && strcmp(start.voters.names[0], "a") == 0);
  assert(!start.old_voters.count && !start.target.count && strcmp(start.group, "book") == 0);

  Change alice = {0}, bob = {0};
  assert(quorumkit_raft_peer_add_voter(a, now, &start, "a", &alice) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_remove_voter(a, now, &start, "a", &alice) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_remove_voter(a, now, &start, "b", &alice) == QUORUMKIT_RAFT_PEER_INVALID);

  Membership wrong = start;
  wrong.group = "other";
  assert(quorumkit_raft_peer_add_voter(a, now, &wrong, "b", &alice) == QUORUMKIT_RAFT_PEER_STALE);
  wrong = start;
  wrong.voters.names = voters + 1;
  assert(quorumkit_raft_peer_add_voter(a, now, &wrong, "b", &alice) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_add_voter(a, now, &wrong, "c", &alice) == QUORUMKIT_RAFT_PEER_STALE);
  assert(!alice.number);
  Drained(a);

  Commit commit = {0};
  assert(quorumkit_raft_peer_add_voter(a, now, &start, "b", &alice) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_change(a, alice, &commit) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Effect lost = Take(a, QUORUMKIT_RAFT_SEND);
  Drained(a);
  assert(quorumkit_raft_peer_check_change(a, alice, &commit) == QUORUMKIT_RAFT_PEER_PENDING);
  assert(quorumkit_raft_peer_add_voter(a, now, &start, "b", &bob) == QUORUMKIT_RAFT_PEER_BUSY);
  assert(!bob.number && !commit.group);

  now += 10000;
  assert(quorumkit_raft_peer_add_voter(a, now, &start, "b", &bob) == QUORUMKIT_RAFT_PEER_OK);
  Round(a, b, now);
  assert(quorumkit_raft_peer_complete(a, now, "b", lost.ticket, empty) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_change(a, alice, &commit) == QUORUMKIT_RAFT_PEER_UNKNOWN);
  assert(quorumkit_raft_peer_check_change(b, bob, &commit) == QUORUMKIT_RAFT_PEER_INVALID);

  // B learns the opening entry, the joint list and then the final list.
  for (int i = 0; i < 3; ++i) {
    assert(quorumkit_raft_peer_check_change(a, bob, &commit) == QUORUMKIT_RAFT_PEER_PENDING);
    now += 100;
    assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
    Round(a, b, now);
  }

  assert(quorumkit_raft_peer_check_change(a, alice, &commit) == QUORUMKIT_RAFT_PEER_UNKNOWN);
  assert(!commit.group);
  assert(quorumkit_raft_peer_check_change(a, bob, &commit) == QUORUMKIT_RAFT_PEER_OK);
  assert(strcmp(commit.group, "book") == 0 && commit.position.index == 3 && commit.position.term == term);
  assert(quorumkit_raft_peer_check_applied(a, commit) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_applied(b, commit) == QUORUMKIT_RAFT_PEER_PENDING);

  Read next;
  Membership pair;
  assert(quorumkit_raft_peer_read_membership(a, now, term, &next) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_membership(a, next, &pair) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Round(a, b, now);
  assert(quorumkit_raft_peer_check_membership(a, read, &pair) == QUORUMKIT_RAFT_PEER_STALE);
  assert(quorumkit_raft_peer_check_membership(a, next, &pair) == QUORUMKIT_RAFT_PEER_OK);
  assert(pair.voters.count == 2 && strcmp(pair.voters.names[1], "b") == 0 && pair.configuration_index == 3);
  assert(quorumkit_raft_peer_check_applied(b, commit) == QUORUMKIT_RAFT_PEER_OK);

  FreshRead(a, b, &now, term);

  quorumkit_raft_quorum_read read_before_removal;
  assert(quorumkit_raft_peer_begin_read(a, now, term, &read_before_removal) == QUORUMKIT_RAFT_PEER_OK);
  Round(a, b, now);

  Change shrink;
  assert(quorumkit_raft_peer_remove_voter(a, now, &pair, "b", &shrink) == QUORUMKIT_RAFT_PEER_OK);
  Round(a, b, now);
  assert(quorumkit_raft_peer_check_read(a, read_before_removal) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(quorumkit_raft_peer_check_change(a, shrink, &commit) == QUORUMKIT_RAFT_PEER_OK);
  assert(commit.position.index == 5 && commit.position.term == term);
  assert(quorumkit_raft_peer_remove_voter(a, now, &pair, "b", &bob) == QUORUMKIT_RAFT_PEER_STALE);
  Retire(a, b, now, term);
  quorumkit_raft_peer_close(a);

  assert(Reopen("book", "a", "leader", now, &a) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_change(a, shrink, &commit) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_check_membership(a, next, &pair) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_tick(a, Inspect(a).deadline_ms) == QUORUMKIT_RAFT_PEER_OK);
  assert(Inspect(a).leader_ready && Inspect(a).applied == 6);
  quorumkit_raft_peer_close(a);
}

// Deliver one request in a pair. A transfer can start a vote on the
// receiver, so leave any new requests for the next turn.
static void Pass(Peer* from, const char* sender, Peer* to, uint64_t now) {
  const Effect send = Take(from, QUORUMKIT_RAFT_SEND);
  Drained(from);

  assert(quorumkit_raft_peer_deliver(to, now, sender, send.bytes) == QUORUMKIT_RAFT_PEER_OK);
  Bytes reply = Reply(to);
  assert(quorumkit_raft_peer_complete(from, now, send.destination, send.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
}

static void Handoff(void) {
  Peer *a, *b;
  assert(Create("fees", "a", "front", voters, 2, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  assert(Create("fees", "b", "north", voters, 2, 0, &b) == QUORUMKIT_RAFT_PEER_OK);

  const char* leader;
  bool transferring;
  assert(quorumkit_raft_peer_leadership(a, &leader, &transferring) == QUORUMKIT_RAFT_PEER_OK);
  assert(!leader && !transferring);

  const uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  Pass(a, "a", b, now);  // Pre-vote.
  Pass(a, "a", b, now);  // Vote.
  Pass(a, "a", b, now);  // Opening entry.
  const uint64_t term = Inspect(a).term;

  // A stale handle has no say in the choice of target, even on A.
  assert(quorumkit_raft_peer_transfer(a, now, term - 1, "a") == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(quorumkit_raft_peer_transfer(a, now, term - 1, "b") == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(quorumkit_raft_peer_transfer(b, now, term, "a") == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(quorumkit_raft_peer_transfer(a, now, term, "a") == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_transfer(a, now, term, "c") == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_transfer(a, now, term, NULL) == QUORUMKIT_RAFT_PEER_INVALID);

  quorumkit_raft_write *queued, *busy;
  assert(quorumkit_raft_peer_queue_write(a, term, now + 1, command, &queued) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_queue_write(a, term, now + 1, command, &busy) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_transfer(a, now, term, "b") == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_leadership(a, &leader, &transferring) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  const Effect handoff = Take(a, QUORUMKIT_RAFT_SEND);
  Drained(a);
  assert(quorumkit_raft_peer_leadership(a, &leader, &transferring) == QUORUMKIT_RAFT_PEER_OK);
  assert(transferring && strcmp(leader, "a") == 0);

  // B starts its campaign. A must refuse new charges even before
  // it gets B's reply or learns about the higher term.
  assert(quorumkit_raft_peer_deliver(b, now, "a", handoff.bytes) == QUORUMKIT_RAFT_PEER_OK);
  Bytes reply = Reply(b);
  Position charge;
  assert(quorumkit_raft_peer_submit(a, now, term, command, &charge) == QUORUMKIT_RAFT_PEER_BUSY);
  assert(quorumkit_raft_peer_start_write(a, now, busy, &charge) == QUORUMKIT_RAFT_PEER_BUSY);
  assert(quorumkit_raft_write_cancel(busy) == QUORUMKIT_RAFT_PEER_CANCELLED);
  quorumkit_raft_write_close(busy);
  assert(quorumkit_raft_peer_complete(a, now, "b", handoff.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
  Pass(b, "b", a, now);  // Vote in the next term.
  Pass(b, "b", a, now);  // B's first entry tells A who won.

  assert(Inspect(b).leader_ready && Inspect(a).term > term);
  assert(quorumkit_raft_peer_leadership(a, &leader, &transferring) == QUORUMKIT_RAFT_PEER_OK);
  assert(!transferring && strcmp(leader, "b") == 0);
  assert(quorumkit_raft_peer_submit(a, now, term, command, &charge) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(quorumkit_raft_peer_start_write(a, now, queued, &charge) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(quorumkit_raft_write_cancel(queued) == QUORUMKIT_RAFT_PEER_CANCELLED);
  quorumkit_raft_write_close(queued);

  quorumkit_raft_peer_close(b);
  quorumkit_raft_peer_close(a);
}

static int Remove(const char* path, const struct stat* info, int kind, struct FTW* visit) {
  (void)info;
  (void)kind;
  (void)visit;
  return remove(path);
}

int main(void) {
  char path[] = "/tmp/qk-peer.XXXXXX";
  assert(mkdtemp(path) && chdir(path) == 0);

  Names();
  SnapshotSizes();
  One();
  FailedSave();
  FailedReplay();
  StopAboveCut();
  StopDuringRestore();
  Three();
  Resize();
  Handoff();

  assert(chdir("/") == 0 && nftw(path, Remove, 16, FTW_DEPTH | FTW_PHYS) == 0);
}
