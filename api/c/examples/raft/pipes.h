#ifndef QUORUMKIT_EXAMPLES_RAFT_PIPES_H
#define QUORUMKIT_EXAMPLES_RAFT_PIPES_H

#include "quorumkit/raft/peer.h"

#ifdef __cplusplus
extern "C" {
#endif

// One run of cluster.py gives each voter a fresh log and private pipes.
// Keep the last reply until the caller has applied all the commands.
typedef struct {
  uint64_t instance;
  bool offered;
  char sender;
  uint64_t call;
  quorumkit_raft_bytes reply;
} shop_pipes;

typedef enum { SHOP_LEADER, SHOP_APPLY, SHOP_STOP, SHOP_FAILED } shop_kind;

typedef struct {
  shop_kind kind;
  uint64_t term;
  quorumkit_raft_bytes command;
} shop_event;

uint64_t shop_now(void);

// Wait for the first chance to submit an order, a committed command or
// shutdown. Apply a command before the next call. Its bytes last until then.
shop_event shop_wait(shop_pipes* pipes, quorumkit_raft_peer* peer);

// Report one local read and keep serving peers until the launcher stops us.
bool shop_report(const char* local, quorumkit_raft_bytes name);

#ifdef __cplusplus
}
#endif

#endif
