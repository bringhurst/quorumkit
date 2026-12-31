// A checks the verified book, then closes after decoding the private
// seed. A new process can resume the same import and publish that cut.
#include "quorumkit/raft/seed.h"

#include <assert.h>
#include <string.h>

static void check_book(quorumkit_raft_bytes book) {
  const uint8_t expected[] = {2, 41, 7, 7, 42, 2, 9};
  assert(book.size == sizeof(expected) && memcmp(book.data, expected, book.size) == 0);
}

void seed_book(const quorumkit_raft_seed_options* options, quorumkit_raft_seed_mode mode, bool finish) {
  quorumkit_raft_seed* job = NULL;
  quorumkit_raft_bytes book = {NULL, 13};
  quorumkit_raft_seed_options short_ticket = *options;
  --short_ticket.decision.size;
  assert(quorumkit_raft_seed_open(&short_ticket, &job, &book) == QUORUMKIT_RAFT_SEED_INVALID);
  assert(!job && !book.data && book.size == 13);

  assert(quorumkit_raft_seed_open(options, &job, &book) == QUORUMKIT_RAFT_SEED_OK);
  check_book(book);
  quorumkit_raft_seed* other = NULL;
  assert(quorumkit_raft_seed_open(options, &other, &book) == QUORUMKIT_RAFT_SEED_BUSY && !other);
  quorumkit_raft_seed_receipt cut = {0};
  assert(quorumkit_raft_seed_publish(job, &cut) == QUORUMKIT_RAFT_SEED_INVALID);
  assert(!cut.source.group && !cut.target.group);

  assert(quorumkit_raft_seed_reopen(job, mode, &book) == QUORUMKIT_RAFT_SEED_OK);
  check_book(book);
  if (finish) {
    assert(quorumkit_raft_seed_publish(job, &cut) == QUORUMKIT_RAFT_SEED_OK);
    assert(strcmp(cut.source.group, "fees") == 0 && cut.source.position.term == 8 && cut.source.position.index == 21);
    assert(strcmp(cut.target.group, "fees-east") == 0 && cut.target.position.term == 2 &&
           cut.target.position.index == 1);
    assert(quorumkit_raft_seed_publish(job, &cut) == QUORUMKIT_RAFT_SEED_INVALID);
  }
  quorumkit_raft_seed_close(job);
}
