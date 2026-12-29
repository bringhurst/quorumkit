// Which entry gave B a vote? Report each stable view and receipt to
// the launcher. It checks the log positions across all five callers.
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "quorumkit/raft/peer.h"

struct Shop {
  quorumkit_raft_peer* peer;
  uint64_t term;
  char sales[32];
  size_t used;
  int count;
};

static uint64_t Now(void) {
  struct timespec now;
  assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
  return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void Drain(struct Shop* shop, quorumkit_raft_peer_result status) {
  quorumkit_raft_effect effect;
  quorumkit_raft_peer_result result;
  while ((result = quorumkit_raft_peer_next(shop->peer, &effect)) == QUORUMKIT_RAFT_PEER_OK) {
    assert(effect.kind == QUORUMKIT_RAFT_APPLY);
    assert(effect.bytes.size && effect.bytes.size < sizeof(shop->sales) - shop->used);

    memcpy(shop->sales + shop->used, effect.bytes.data, effect.bytes.size);
    shop->used += effect.bytes.size;
    ++shop->count;
  }

  assert(result == QUORUMKIT_RAFT_PEER_EMPTY);
  assert(status == QUORUMKIT_RAFT_PEER_OK);
}

static void Step(struct Shop* shop) {
  assert(quorumkit_raft_peer_wait(shop->peer, Now(), 50) == QUORUMKIT_RAFT_PEER_OK);
  Drain(shop, quorumkit_raft_peer_step(shop->peer, Now()));
}

static quorumkit_raft_membership Membership(struct Shop* shop) {
  quorumkit_raft_membership_read read;
  Drain(shop, quorumkit_raft_peer_read_membership(shop->peer, Now(), shop->term, &read));

  quorumkit_raft_membership view;
  quorumkit_raft_peer_result result;
  while ((result = quorumkit_raft_peer_check_membership(shop->peer, read, &view)) == QUORUMKIT_RAFT_PEER_PENDING) {
    Step(shop);
  }

  assert(result == QUORUMKIT_RAFT_PEER_OK);
  assert(!view.old_voters.count && !view.target.count);
  printf("%s %" PRIu64 " %" PRIu64 " %" PRIu64 " ", view.group, view.term, view.configuration_index, view.applied);
  for (size_t i = 0; i < view.voters.count; ++i) {
    fputs(view.voters.names[i], stdout);
  }
  puts("");
  return view;
}

static void Change(struct Shop* shop, const char* names, bool add) {
  for (; *names; ++names) {
    const char voter[] = {*names, '\0'};
    const quorumkit_raft_membership approved = Membership(shop);
    quorumkit_raft_voter_change ticket;
    if (add) {
      Drain(shop, quorumkit_raft_peer_add_voter(shop->peer, Now(), &approved, voter, &ticket));
    } else {
      Drain(shop, quorumkit_raft_peer_remove_voter(shop->peer, Now(), &approved, voter, &ticket));
    }

    quorumkit_raft_voter_receipt receipt;
    quorumkit_raft_peer_result result;
    while ((result = quorumkit_raft_peer_check_change(shop->peer, ticket, &receipt)) == QUORUMKIT_RAFT_PEER_PENDING) {
      Step(shop);
    }

    assert(result == QUORUMKIT_RAFT_PEER_OK);
    printf("%s %" PRIu64 " %" PRIu64 "\n", receipt.group, receipt.position.term, receipt.position.index);
  }
}

static void Sell(struct Shop* shop, const char* name) {
  const quorumkit_raft_bytes order = {(const uint8_t*)name, strlen(name)};
  quorumkit_raft_log_position position;
  Drain(shop, quorumkit_raft_peer_submit(shop->peer, Now(), shop->term, order, &position));
}

int main(int argc, char** argv) {
  assert(argc == 6);
  setvbuf(stdout, NULL, _IOLBF, 0);

  const bool reopen = strcmp(argv[1], "reopen") == 0;
  const bool leader = strcmp(argv[2], "a") == 0;

  struct Shop shop = {0};
  quorumkit_raft_peer_result result;
  if (reopen) {
    result = quorumkit_raft_peer_reopen("registry", argv[2], argv[3], Now(), &shop.peer);
  } else if (leader) {
    const char* voters[] = {"a"};
    result = quorumkit_raft_peer_create("registry", argv[2], argv[3], voters, 1, Now(), &shop.peer);
  } else {
    result = quorumkit_raft_peer_join_as_learner("registry", argv[2], argv[3], Now(), &shop.peer);
  }

  assert(result == QUORUMKIT_RAFT_PEER_OK);
  Drain(&shop, result);
  assert(quorumkit_raft_peer_connect(shop.peer, argv[4], 500) == QUORUMKIT_RAFT_PEER_OK);

  if (leader) {
    quorumkit_raft_peer_view view;
    do {
      Step(&shop);
      assert(quorumkit_raft_peer_inspect(shop.peer, &view) == QUORUMKIT_RAFT_PEER_OK);
    } while (!view.leader_ready);

    shop.term = view.term;
    if (reopen) {
      Membership(&shop);
      Sell(&shop, "Gus");
    } else {
      Sell(&shop, "Steve");
      Change(&shop, "bcde", true);
      Sell(&shop, "Shirley");
    }
  }

  while (shop.count < (reopen ? 3 : 2)) {
    Step(&shop);
  }

  puts(shop.sales);

  if (!reopen) {
    while (access(leader ? argv[1] : argv[5], F_OK) == 0) {
      Step(&shop);
    }
    assert(errno == ENOENT);

    if (leader) {
      Change(&shop, "edcb", false);
      Membership(&shop);
    }
  }

  quorumkit_raft_peer_close(shop.peer);
  return 0;
}
