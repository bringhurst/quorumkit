// Lose the first reply and export the first two saved results in C.
#include "quorumkit/raft/backup.h"

#include <string.h>
#include <unistd.h>

#include "backup_book.h"

static void Submit(quorumkit_raft_peer* peer, uint64_t now, uint64_t term, Book* book, uint8_t id, uint8_t fee) {
  const uint8_t bytes[] = {id, fee};
  const quorumkit_raft_bytes data = {bytes, sizeof(bytes)};
  quorumkit_raft_log_position position;
  assert(quorumkit_raft_peer_submit(peer, now, term, data, &position) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_effect event;
  assert(quorumkit_raft_peer_next(peer, &event) == QUORUMKIT_RAFT_PEER_OK);
  assert(event.kind == QUORUMKIT_RAFT_APPLY && event.bytes.size == 2 && event.position.index == position.index);
  assert(Charge(book, event.bytes.data[0], event.bytes.data[1]) > 0);
  assert(quorumkit_raft_peer_next(peer, &event) == QUORUMKIT_RAFT_PEER_EMPTY);
}

int main(int argc, char** argv) {
  assert(argc == 3);
  if (strcmp(argv[1], "read") == 0) return ReadBook();
  assert(strcmp(argv[1], "write") == 0 && chdir(argv[2]) == 0);

  const char* names[] = {"a"};
  const quorumkit_raft_peer_options options = {"fees",     "a",         "voter", QUORUMKIT_RAFT_BOOTSTRAP,
                                               {names, 1}, "receipts/1"};
  quorumkit_raft_peer* peer;
  assert(quorumkit_raft_peer_open(&options, 0, &peer) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_peer_view view;
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  const uint64_t now = view.deadline_ms;
  assert(quorumkit_raft_peer_tick(peer, now) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_inspect(peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  Book book = {{0}};
  Submit(peer, now, view.term, &book, 41, 7);
  Submit(peer, now, view.term, &book, 42, 2);
  const quorumkit_raft_bytes state = {book.bytes, 7};
  assert(quorumkit_raft_peer_snapshot(peer, now, state) == QUORUMKIT_RAFT_PEER_OK);

  const quorumkit_raft_export_options request = {"queue", "registry-2026",   "morning",       "fees", "receipts/1",
                                                 3,       256 * 1024 * 1024, 64 * 1024 * 1024};
  quorumkit_raft_export* job;
  assert(quorumkit_raft_export_reserve(&request, &job) == QUORUMKIT_RAFT_EXPORT_OK);
  quorumkit_raft_log_position cut;
  assert(quorumkit_raft_peer_pin(peer, job, &cut) == QUORUMKIT_RAFT_EXPORT_OK && cut.index == 3);
  quorumkit_raft_peer_close(peer);
  assert(quorumkit_raft_export_finish(job) == QUORUMKIT_RAFT_EXPORT_OK);
  quorumkit_raft_export_close(job);
}
