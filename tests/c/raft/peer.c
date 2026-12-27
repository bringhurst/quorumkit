#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _XOPEN_SOURCE 700
#endif

#include "quorumkit/raft/peer.h"

#include <assert.h>
#include <ftw.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

// A and B are enough to elect A. Leave C offline and try to answer B's
// calls in C's name. No command can reach the till until the right voter
// answers. See Raft, sections 5.2 and 5.3.
typedef quorumkit_raft_peer Peer;
typedef quorumkit_raft_peer_view View;
typedef quorumkit_raft_effect Effect;
typedef quorumkit_raft_bytes Bytes;
typedef quorumkit_raft_log_position Position;

static const Bytes empty = {0};
static const uint8_t sale[] = {'A', 0, 255};
static const Bytes order = {sale, sizeof(sale)};
static const char* const voters[] = {"a", "b", "c"};

static View Inspect(Peer* peer) {
  View view;
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  return view;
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
  assert(quorumkit_raft_peer_tick(peer, 5000) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_connect(peer, "missing", 1000) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_wait(peer, 5000, 0) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_step(peer, 5000) == QUORUMKIT_RAFT_PEER_INVALID);
  return NULL;
}

static void One(void) {
  Peer* a = NULL;
  const char* repeated[] = {"a", "a"};
  assert(quorumkit_raft_peer_create("moon", "a", "one", repeated, 2, 0, &a) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_create("moon", "b", "one", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_create("moon", "a", "one", voters, 513, 0, &a) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_create("moon", "a", "", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(!a && access("one", F_OK) != 0);

  assert(quorumkit_raft_peer_create("moon", "a", "one", voters, 1, 10, &a) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_connect(a, NULL, 1000) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_connect(a, "missing", 0) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_connect(a, "missing", 60001) == QUORUMKIT_RAFT_PEER_INVALID);
#ifdef TEST_RAFT_TLS
  assert(quorumkit_raft_peer_connect(a, "missing", 1000) == QUORUMKIT_RAFT_PEER_CONFIG);
#else
  assert(quorumkit_raft_peer_connect(a, "missing", 1000) == QUORUMKIT_RAFT_PEER_UNAVAILABLE);
#endif

  Peer* other = NULL;
  assert(quorumkit_raft_peer_reopen("moon", "a", "one", 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(!other);

  pthread_t worker;
  assert(pthread_create(&worker, NULL, OtherThread, a) == 0);
  assert(pthread_join(worker, NULL) == 0);
  assert(quorumkit_raft_peer_tick(a, 9) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_snapshot(a, 10, empty) == QUORUMKIT_RAFT_PEER_INVALID);

  Position position = {0};
  assert(quorumkit_raft_peer_submit(a, 10, 0, order, &position) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  const uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  const View leader = Inspect(a);
  assert(leader.leader_ready && leader.applied == 1);

  const Bytes bad = {sale, 64 * 1024 * 1024 + 1};
  assert(quorumkit_raft_peer_submit(a, now, leader.term, bad, &position) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_submit(a, now, 0, empty, &position) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(!position.index);
  assert(quorumkit_raft_peer_submit(a, now, leader.term, empty, &position) == QUORUMKIT_RAFT_PEER_OK);
  assert(position.index == 2 && position.term == leader.term);

  View view;
  assert(quorumkit_raft_peer_inspect(a, &view) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  assert(quorumkit_raft_peer_snapshot(a, now, order) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Effect applied = Take(a, QUORUMKIT_RAFT_APPLY);
  assert(applied.bytes.size == 0 && applied.position.index == 2);
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Drained(a);

  assert(quorumkit_raft_peer_snapshot(a, now, order) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_peer_close(a);
  assert(quorumkit_raft_peer_reopen("moon", "b", "one", 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(quorumkit_raft_peer_reopen("other", "a", "one", 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(quorumkit_raft_peer_create("moon", "a", "one", voters, 1, 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(!other);

  assert(quorumkit_raft_peer_reopen("moon", "a", "one", 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  Effect loaded = Take(a, QUORUMKIT_RAFT_RESTORE);
  assert(quorumkit_raft_peer_connect(a, "missing", 1000) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Drained(a);
  assert(loaded.position.index == 2 && loaded.bytes.size == sizeof(sale));
  assert(memcmp(loaded.bytes.data, sale, sizeof(sale)) == 0);
  assert(Inspect(a).applied == 2);
  quorumkit_raft_peer_close(a);

  assert(truncate("one/quorumkit/identity.v1", 2) == 0);
  assert(quorumkit_raft_peer_reopen("moon", "a", "one", 0, &other) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(!other);
}

// Turn the snapshot's destination into a directory. A failed publication
// must stop the peer even if it already applied the sale.
static void FailedSave(void) {
  Peer* a;
  assert(quorumkit_raft_peer_create("moon", "a", "fault", voters, 1, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);

  Position position;
  assert(quorumkit_raft_peer_submit(a, now, Inspect(a).term, order, &position) == QUORUMKIT_RAFT_PEER_OK);
  Take(a, QUORUMKIT_RAFT_APPLY);
  Drained(a);

  assert(mkdir("fault/quorumkit/image", 0700) == 0);
  assert(quorumkit_raft_peer_snapshot(a, now, order) == QUORUMKIT_RAFT_PEER_STOPPED);
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_STOPPED);
  Effect effect;
  assert(quorumkit_raft_peer_next(a, &effect) == QUORUMKIT_RAFT_PEER_STOPPED);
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

static Bytes Deliver(Peer* b, uint64_t now, Call call) {
  Bytes request = {call.data, call.size};
  Bytes reply = {0};
  const View before = Inspect(b);
  assert(quorumkit_raft_peer_receive(b, now, "c", request, &reply) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(!reply.data && Inspect(b).term == before.term);
  assert(quorumkit_raft_peer_receive(b, now, "a", request, &reply) == QUORUMKIT_RAFT_PEER_OK);
  free(call.data);
  assert(reply.size);
  return reply;
}

static void Exchange(Peer* a, Peer* b, uint64_t now) {
  Call call = ToB(a, now);
  Bytes reply = Deliver(b, now, call);
  Drained(b);
  assert(quorumkit_raft_peer_complete(a, now, "c", call.ticket, reply) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_complete(a, now, "b", call.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
}

static void Three(void) {
  Peer *a, *b;
  assert(quorumkit_raft_peer_create("moon", "a", "a", voters, 3, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_create("moon", "b", "b", voters, 3, 0, &b) == QUORUMKIT_RAFT_PEER_OK);
  Bytes none = {0};
  assert(quorumkit_raft_peer_receive(b, 0, "a", empty, &none) == QUORUMKIT_RAFT_PEER_INVALID);

  uint64_t now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  Call old = ToB(a, now);
  Bytes late = Deliver(b, now, old);
  quorumkit_raft_peer_close(a);

  assert(quorumkit_raft_peer_reopen("moon", "a", "a", now, &a) == QUORUMKIT_RAFT_PEER_OK);
  now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  Call call = ToB(a, now);
  assert(old.ticket.number == call.ticket.number && old.ticket.instance != call.ticket.instance);
  assert(quorumkit_raft_peer_complete(a, now, "b", old.ticket, late) == QUORUMKIT_RAFT_PEER_INVALID);
  Drained(a);

  Bytes yes = Deliver(b, now, call);
  assert(quorumkit_raft_peer_complete(a, now, "b", call.ticket, yes) == QUORUMKIT_RAFT_PEER_OK);
  Exchange(a, b, now);
  Exchange(a, b, now);
  View leader = Inspect(a);
  assert(leader.leader_ready);

  Position position;
  assert(quorumkit_raft_peer_submit(a, now, leader.term, order, &position) == QUORUMKIT_RAFT_PEER_OK);
  Exchange(a, b, now);
  Effect applied = Take(a, QUORUMKIT_RAFT_APPLY);
  Drained(a);
  assert(applied.position.index == position.index && applied.position.term == position.term);
  assert(applied.bytes.size == sizeof(sale) && memcmp(applied.bytes.data, sale, sizeof(sale)) == 0);
  assert(Inspect(b).applied < position.index);

  // The next heartbeat tells B which entries to apply, even after a crash.
  quorumkit_raft_peer_close(b);
  assert(quorumkit_raft_peer_reopen("moon", "b", "b", now, &b) == QUORUMKIT_RAFT_PEER_OK);
  now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);
  call = ToB(a, now);
  Bytes reply = Deliver(b, now, call);
  applied = Take(b, QUORUMKIT_RAFT_APPLY);
  Drained(b);
  assert(applied.position.index == position.index && applied.position.term == position.term);
  assert(applied.bytes.size == sizeof(sale) && memcmp(applied.bytes.data, sale, sizeof(sale)) == 0);
  assert(quorumkit_raft_peer_complete(a, now, "b", call.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_complete(a, now, "b", call.ticket, reply) == QUORUMKIT_RAFT_PEER_OK);
  Drained(a);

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

  One();
  FailedSave();
  Three();

  assert(chdir("/") == 0 && nftw(path, Remove, 16, FTW_DEPTH | FTW_PHYS) == 0);
}
