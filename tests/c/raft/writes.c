// Alice hangs up during a fee payment. Did the owner start her write?
#ifdef __APPLE__
#define _DARWIN_C_SOURCE
#else
#define _XOPEN_SOURCE 700
#endif

#include <assert.h>
#include <ftw.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "quorumkit/raft/peer.h"

typedef quorumkit_raft_peer Peer;
typedef quorumkit_raft_write Write;
typedef quorumkit_raft_peer_result Result;
typedef quorumkit_raft_commit_position Commit;
typedef quorumkit_raft_log_position Position;

static quorumkit_raft_peer_view Inspect(Peer* peer) {
  quorumkit_raft_peer_view view;
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  return view;
}

static Peer* Elect(bool reopen, uint64_t* now) {
  Peer* peer;
  const char* voters[] = {"a"};
  quorumkit_raft_peer_options options = {
      .group = "fees", .local = "a", .directory = "disk", .start = QUORUMKIT_RAFT_REOPEN};
  if (!reopen) {
    options.start = QUORUMKIT_RAFT_BOOTSTRAP;
    options.voters = (quorumkit_raft_peer_names){voters, 1};
  }
  assert(quorumkit_raft_peer_open(&options, 0, &peer) == QUORUMKIT_RAFT_PEER_OK);

  *now = Inspect(peer).deadline_ms;
  assert(quorumkit_raft_peer_tick(peer, *now) == QUORUMKIT_RAFT_PEER_OK);
  return peer;
}

static Write* Queue(Peer* peer, uint64_t deadline, uint8_t request) {
  // Request numbers belong to Alice. The command buffer dies here.
  uint8_t bytes[] = {request, 3};
  const quorumkit_raft_bytes command = {bytes, sizeof(bytes)};
  Write* write;
  assert(quorumkit_raft_peer_queue_write(peer, Inspect(peer).term, deadline, command, &write) ==
         QUORUMKIT_RAFT_PEER_OK);
  return write;
}

// Apply the charge and save the resulting balance together. A retry
// returns the original balance even after another request has applied.
typedef struct {
  unsigned balance;
  unsigned saved[256];
} Book;

static unsigned Apply(Peer* peer, Book* book, uint8_t request, Position expected) {
  quorumkit_raft_effect effect;
  assert(quorumkit_raft_peer_next(peer, &effect) == QUORUMKIT_RAFT_PEER_OK);
  assert(effect.kind == QUORUMKIT_RAFT_APPLY && effect.bytes.size == 2);
  assert(effect.position.term == expected.term && effect.position.index == expected.index);
  assert(effect.bytes.data[0] == request && effect.bytes.data[1] == 3);

  if (!book->saved[request]) {
    book->balance += effect.bytes.data[1];
    book->saved[request] = book->balance;
  }
  return book->saved[request];
}

static void Drain(Peer* peer) {
  quorumkit_raft_effect effect;
  assert(quorumkit_raft_peer_next(peer, &effect) == QUORUMKIT_RAFT_PEER_EMPTY);
}

static void Payments(void) {
  uint64_t now;
  Peer* a = Elect(false, &now);
  const uint64_t deadline = now + 10;
  Commit reply = {0};
  Position first = {0};
  Book book = {0};

  Write* early = Queue(a, deadline, 41);
  assert(quorumkit_raft_peer_check_write(a, now, early, &reply) == QUORUMKIT_RAFT_PEER_PENDING);
  assert(quorumkit_raft_write_cancel(early) == QUORUMKIT_RAFT_PEER_CANCELLED);
  assert(quorumkit_raft_peer_start_write(a, now, early, &first) == QUORUMKIT_RAFT_PEER_CANCELLED);
  assert(!first.index && !reply.group);
  quorumkit_raft_write_close(early);

  Write* expired = Queue(a, now + 1, 41);
  assert(quorumkit_raft_peer_start_write(a, now + 1, expired, &first) == QUORUMKIT_RAFT_PEER_CANCELLED);
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(Inspect(a).applied == 1);
  quorumkit_raft_write_close(expired);

  Write* refused = NULL;
  const uint64_t term = Inspect(a).term;
  const quorumkit_raft_bytes empty = {0};
  const quorumkit_raft_bytes bad = {NULL, 1};
  assert(quorumkit_raft_peer_queue_write(a, term, now + 1, empty, &refused) == QUORUMKIT_RAFT_PEER_CANCELLED);
  assert(quorumkit_raft_peer_queue_write(a, term - 1, deadline, empty, &refused) == QUORUMKIT_RAFT_PEER_NOT_LEADER);
  assert(quorumkit_raft_peer_queue_write(a, term, deadline, bad, &refused) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(!refused && !first.index);

  // A single voter commits during admission. A cancelled wait cannot
  // suppress the callback or turn its result into a reply.
  Write* lost = Queue(a, deadline, 41);
  assert(quorumkit_raft_peer_start_write(a, now + 2, lost, &first) == QUORUMKIT_RAFT_PEER_OK);
  assert(first.index == 2);
  assert(quorumkit_raft_write_cancel(lost) == QUORUMKIT_RAFT_PEER_UNKNOWN);
  assert(Apply(a, &book, 41, first) == 3);
  Drain(a);
  assert(quorumkit_raft_peer_check_write(a, now + 3, lost, &reply) == QUORUMKIT_RAFT_PEER_UNKNOWN);
  quorumkit_raft_write_close(lost);

  // The same deadline also covers time spent applying the command.
  Write* late = Queue(a, deadline, 42);
  Position second;
  assert(quorumkit_raft_peer_start_write(a, deadline - 1, late, &second) == QUORUMKIT_RAFT_PEER_OK);
  assert(Apply(a, &book, 42, second) == 6);
  assert(quorumkit_raft_peer_check_write(a, deadline - 1, late, &reply) == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN);
  Drain(a);
  assert(quorumkit_raft_peer_check_write(a, deadline, late, &reply) == QUORUMKIT_RAFT_PEER_UNKNOWN);
  assert(!reply.group);
  quorumkit_raft_write_close(late);

  Write* old = Queue(a, deadline + 100, 41);
  quorumkit_raft_peer_close(a);
  a = Elect(true, &now);
  book = (Book){0};
  assert(Apply(a, &book, 41, first) == 3);
  assert(Apply(a, &book, 42, second) == 6);
  Drain(a);

  Position proposed;
  assert(quorumkit_raft_peer_start_write(a, now, old, &proposed) == QUORUMKIT_RAFT_PEER_INVALID);
  assert(quorumkit_raft_peer_check_write(a, now, old, &reply) == QUORUMKIT_RAFT_PEER_INVALID);
  quorumkit_raft_write_close(old);

  Write* retry = Queue(a, now + 10, 41);
  assert(quorumkit_raft_peer_start_write(a, now, retry, &proposed) == QUORUMKIT_RAFT_PEER_OK);
  assert(Apply(a, &book, 41, proposed) == 3 && book.balance == 6);
  Drain(a);
  assert(quorumkit_raft_peer_check_write(a, now, retry, &reply) == QUORUMKIT_RAFT_PEER_OK);
  assert(strcmp(reply.group, "fees") == 0 && reply.position.index == 5 && reply.position.term > first.term);
  assert(quorumkit_raft_write_cancel(retry) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_check_write(a, now + 10, retry, &reply) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_start_write(a, now + 10, retry, &proposed) == QUORUMKIT_RAFT_PEER_INVALID);
  quorumkit_raft_write_close(retry);
  quorumkit_raft_peer_close(a);
}

typedef struct {
  Write* write;
  Result answer;
} Waiter;

static void* HangUp(void* data) {
  Waiter* waiter = data;
  waiter->answer = quorumkit_raft_write_cancel(waiter->write);
  return NULL;
}

static void Race(void) {
  uint64_t now;
  Peer* a;
  const char* voters[] = {"a"};
  const quorumkit_raft_peer_options options = {"fees", "a", "race", QUORUMKIT_RAFT_BOOTSTRAP, {voters, 1}, NULL};
  assert(quorumkit_raft_peer_open(&options, 0, &a) == QUORUMKIT_RAFT_PEER_OK);
  now = Inspect(a).deadline_ms;
  assert(quorumkit_raft_peer_tick(a, now) == QUORUMKIT_RAFT_PEER_OK);

  Book book = {0};
  uint64_t index = 1;
  for (uint8_t request = 1; request <= 16; ++request) {
    Waiter waiter = {.write = Queue(a, now + 1, request)};
    pthread_t caller;
    assert(pthread_create(&caller, NULL, HangUp, &waiter) == 0);

    // Cancellation can win before admission, during the save or after
    // confirmation. Only admission consumes a log position.
    Position position;
    const Result result = quorumkit_raft_peer_start_write(a, now, waiter.write, &position);
    if (result == QUORUMKIT_RAFT_PEER_OK) {
      ++index;
      assert(position.index == index);
      Apply(a, &book, request, position);
      Drain(a);
    } else {
      assert(result == QUORUMKIT_RAFT_PEER_CANCELLED);
    }

    Commit reply = {0};
    const Result answer = quorumkit_raft_peer_check_write(a, now, waiter.write, &reply);
    assert(pthread_join(caller, NULL) == 0);
    assert(answer == waiter.answer);
    if (result == QUORUMKIT_RAFT_PEER_CANCELLED) {
      assert(answer == QUORUMKIT_RAFT_PEER_CANCELLED);
    } else {
      assert(answer == QUORUMKIT_RAFT_PEER_OK || answer == QUORUMKIT_RAFT_PEER_UNKNOWN);
    }

    assert(reply.position.index == (answer == QUORUMKIT_RAFT_PEER_OK ? index : 0));
    assert(Inspect(a).applied == index);
    quorumkit_raft_write_close(waiter.write);
  }
  quorumkit_raft_peer_close(a);
}

static int Remove(const char* path, const struct stat* info, int kind, struct FTW* visit) {
  (void)info;
  (void)kind;
  (void)visit;
  return remove(path);
}

int main(void) {
  char path[] = "/tmp/qk-writes.XXXXXX";
  assert(mkdtemp(path) && chdir(path) == 0);
  Payments();
  Race();
  assert(chdir("/") == 0 && nftw(path, Remove, 16, FTW_DEPTH | FTW_PHYS) == 0);
}
