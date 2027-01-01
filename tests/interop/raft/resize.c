// Which entry gave B a vote? Report each stable view and position to
// the launcher. It checks the log positions across all five callers.
#include <assert.h>
#include <errno.h>
#include <inttypes.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "quorumkit/raft/capture.h"
#include "quorumkit/raft/peer.h"

enum { kImageSize = 64 * 1024 * 1024 };

struct Registry {
  quorumkit_raft_peer* peer;
  bool transfer;
  uint64_t term;
  char edits[32];
  size_t used;
  int count;
};

static uint64_t Now(void) {
  struct timespec now;
  assert(clock_gettime(CLOCK_MONOTONIC, &now) == 0);
  return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

static void Effects(struct Registry* registry) {
  quorumkit_raft_effect effect;
  quorumkit_raft_peer_result result;
  char candidate[sizeof(registry->edits)];
  size_t prepared = 0;
  while ((result = quorumkit_raft_peer_next(registry->peer, &effect)) == QUORUMKIT_RAFT_PEER_OK) {
    if (effect.kind == QUORUMKIT_RAFT_PREPARE_IMAGE) {
      assert(!registry->used);
      const char* expected = registry->transfer ? "Steve" : "SteveShirley";
      prepared = strlen(expected);
      assert(effect.position.index == (registry->transfer ? 2 : 20));
      assert(effect.bytes.size == (registry->transfer ? kImageSize : prepared));
      assert(memcmp(effect.bytes.data, expected, prepared) == 0);
      for (size_t i = prepared; i < effect.bytes.size; ++i) {
        assert(effect.bytes.data[i] == 0);
      }
      memcpy(candidate, effect.bytes.data, prepared);
      assert(quorumkit_raft_peer_prepared(registry->peer, effect.ticket) == QUORUMKIT_RAFT_PEER_OK);
      continue;
    }

    if (effect.kind == QUORUMKIT_RAFT_RESTORE) {
      assert(prepared && !registry->used && effect.position.index == (registry->transfer ? 2 : 20));
      memcpy(registry->edits, candidate, prepared);
      registry->used = prepared;
      prepared = 0;
    } else {
      assert(effect.kind == QUORUMKIT_RAFT_APPLY);
      assert(effect.bytes.size && effect.bytes.size < sizeof(registry->edits) - registry->used);
      memcpy(registry->edits + registry->used, effect.bytes.data, effect.bytes.size);
      registry->used += effect.bytes.size;
    }

    ++registry->count;
  }

  assert(result == QUORUMKIT_RAFT_PEER_EMPTY);
}

static void Drain(struct Registry* registry, quorumkit_raft_peer_result status) {
  Effects(registry);
  assert(status == QUORUMKIT_RAFT_PEER_OK);
}

// Give every writer the same two volume readings. The first leaves
// just the reserve. The second admits one full image before allocation.
static void Capture(struct Registry* registry) {
  assert(quorumkit_raft_peer_pace_snapshot_transfers(registry->peer, 8 << 20, 68 << 20) == QUORUMKIT_RAFT_PEER_OK);
  const quorumkit_raft_transfer_limits sends = {1, 476 << 20, 6, 500, false};
  quorumkit_raft_transfer_pool* packets;
  assert(quorumkit_raft_transfer_pool_open(&sends, &packets) == QUORUMKIT_RAFT_PEER_OK);
  assert(quorumkit_raft_peer_share_snapshot_transfers(registry->peer, packets) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_transfer_pool_close(packets);

  const uint64_t index = registry->transfer ? 2 : 20;
  const quorumkit_raft_capture_limits limits = {1, 512 << 20, 68 << 20, 16 << 20, 0, 0};
  quorumkit_raft_capture_pool* pool;
  assert(quorumkit_raft_capture_pool_open(&limits, &pool) == QUORUMKIT_RAFT_PEER_OK);
  quorumkit_raft_capture_request request = {.policy = {.max_log_entries = {true, index}, .min_gap = 1},
                                            .check = QUORUMKIT_RAFT_SNAPSHOT_ROUTINE,
                                            .max_state_bytes = kImageSize,
                                            .host_bytes = 128 << 20,
                                            .growth_bytes = 8 << 20,
                                            .block_bytes = 4096,
                                            .minimum = index,
                                            .deadline_ms = Now() + 9000,
                                            .has_free_bytes = true,
                                            .free_bytes = 16 << 20};
  quorumkit_raft_capture_admission result;
  assert(quorumkit_raft_peer_reserve_capture(registry->peer, pool, Now(), &request, &result) == QUORUMKIT_RAFT_PEER_OK);
  assert(result.outcome == QUORUMKIT_RAFT_CAPTURE_RESERVE && !result.ticket);

  request.free_bytes = 128 << 20;
  assert(quorumkit_raft_peer_reserve_capture(registry->peer, pool, Now(), &request, &result) == QUORUMKIT_RAFT_PEER_OK);
  assert(result.outcome == QUORUMKIT_RAFT_CAPTURE_RESERVED && result.ticket && result.index == index);
  assert(result.trigger == QUORUMKIT_RAFT_PLAN_ENTRIES);
  const size_t size = registry->transfer ? kImageSize : registry->used;
  uint8_t* bytes = calloc(size, 1);
  assert(bytes);
  memcpy(bytes, registry->edits, registry->used);
  quorumkit_raft_log_position cut;
  const quorumkit_raft_bytes state = {bytes, size};
  Drain(registry, quorumkit_raft_peer_publish_capture(registry->peer, Now(), result.ticket, state, &cut));
  free(bytes);
  quorumkit_raft_capture_ticket_close(result.ticket);
  assert(cut.term == registry->term && cut.index == index);

  assert(quorumkit_raft_peer_reserve_capture(registry->peer, pool, Now(), &request, &result) == QUORUMKIT_RAFT_PEER_OK);
  assert(result.outcome == QUORUMKIT_RAFT_CAPTURE_UNCHANGED && result.index == index && !result.ticket);
  quorumkit_raft_capture_pool_close(pool);
}

// A local save leaves the application in place. A learner and a new
// owner must activate the same cut before replaying Gus.
static void CheckImage(const struct Registry* registry, uint64_t term, bool restored) {
  const uint64_t cut = registry->transfer ? 2 : 20;
  const uint64_t gus = registry->transfer ? 6 : 21;
  quorumkit_raft_diagnostics view;
  assert(quorumkit_raft_peer_diagnostics(registry->peer, &view) == QUORUMKIT_RAFT_PEER_OK);
  assert(view.has_log && !view.stopped && !view.needs_drain && view.image_step == QUORUMKIT_RAFT_IMAGE_IDLE);
  assert(view.log.snapshot.term == term && view.log.snapshot.index == cut && view.log.first_index == cut + 1);
  assert(view.log.tip.index >= view.log.committed && view.log.committed >= view.log.applied && view.log.applied >= gus);
  assert(view.last_restore.index == (restored ? cut : 0) && view.last_restore.term == (restored ? term : 0));
  assert(view.last_update.index == gus && view.last_update.term == term);

  // Four headers plus Shirley, both voter lists and Gus cost 121
  // bytes. The single-voter suffix starts with just Gus at 27 bytes.
  const uint64_t bytes = registry->transfer ? 121 : 27;
  const quorumkit_raft_snapshot_policy policy = {.max_log_bytes = {true, bytes}, .min_gap = 1};
  quorumkit_raft_snapshot_advice plan;
  assert(quorumkit_raft_peer_plan_snapshot(registry->peer, Now(), &policy, QUORUMKIT_RAFT_SNAPSHOT_ROUTINE, &plan) ==
         QUORUMKIT_RAFT_PEER_OK);
  assert(plan.decision.action == QUORUMKIT_RAFT_PLAN_BYTES && plan.has_bytes);
  assert(plan.snapshot.index == cut && plan.applied >= gus && plan.latest_change == gus);
  assert(plan.applied_bytes == bytes + 24 * (plan.applied - gus));

  quorumkit_raft_installations seen;
  assert(quorumkit_raft_peer_installations(registry->peer, &seen) == QUORUMKIT_RAFT_PEER_OK);
  assert(seen.reopened + seen.activated == (uint64_t)restored);
  assert(seen.validated == seen.published && seen.published == seen.ready && seen.ready == seen.activated);
  if (seen.activated) {
    assert(seen.cut.index == cut && seen.cut.term == term && seen.first_index == 1);
    assert(seen.publication == QUORUMKIT_RAFT_INSTALL_PUBLISHED && seen.through == QUORUMKIT_RAFT_EDIT_LOAD_RETURNED);
    assert(seen.offers == 1 + seen.covered && seen.image_bytes == seen.offers * (kImageSize + 66));
  }

  // Only the original writer sends to B. Add 31 bytes for the method,
  // three counted names and term to the 66 bytes of image framing.
  quorumkit_raft_snapshot_transfers sent;
  assert(quorumkit_raft_peer_snapshot_transfers(registry->peer, &sent) == QUORUMKIT_RAFT_PEER_OK);
  assert(!sent.saturated && !sent.outstanding && sent.replies + sent.no_reply == sent.encoded);
  if (registry->transfer && !restored) {
    assert(sent.encoded == sent.retries + 1 && sent.replies && sent.latest.term == term && sent.latest.index == cut);
    assert(sent.peak_request_bytes == kImageSize + 97);
    assert(sent.request_bytes == sent.encoded * (kImageSize + 97));
    assert(sent.retry_bytes == sent.retries * (kImageSize + 97));
  } else {
    assert(!sent.encoded && !sent.latest.index);
  }

  // Only the writer captured this image. records.py also checks the
  // bytes on disk, including the four-byte file frame omitted here.
  quorumkit_raft_snapshot_saves batch;
  assert(quorumkit_raft_peer_take_saves(registry->peer, &batch) == QUORUMKIT_RAFT_PEER_OK);
  assert(batch.count == (restored ? 0u : 1u) && !batch.dropped);
  quorumkit_raft_snapshot_save last;
  const quorumkit_raft_peer_result status = quorumkit_raft_peer_latest_save(registry->peer, &last);
  assert(status == (restored ? QUORUMKIT_RAFT_PEER_EMPTY : QUORUMKIT_RAFT_PEER_OK));
  if (!restored) {
    assert(last.result == QUORUMKIT_RAFT_SAVE_COMPLETE && last.cut.term == term && last.cut.index == cut);
    assert(last.trigger == QUORUMKIT_RAFT_PLAN_ENTRIES && last.trigger == batch.records[0].trigger);
    assert(last.state_bytes == (registry->transfer ? kImageSize : 12));
    assert(last.image_bytes == (registry->transfer ? kImageSize + 66 : 77));
    assert(last.image_bytes == batch.records[0].image_bytes);
  }
}

static void Step(struct Registry* registry) {
  assert(quorumkit_raft_peer_wait(registry->peer, Now(), 50) == QUORUMKIT_RAFT_PEER_OK);
  Drain(registry, quorumkit_raft_peer_step(registry->peer, Now()));
}

static quorumkit_raft_membership Membership(struct Registry* registry) {
  quorumkit_raft_membership_read read;
  Drain(registry, quorumkit_raft_peer_read_membership(registry->peer, Now(), registry->term, &read));

  quorumkit_raft_membership view;
  quorumkit_raft_peer_result result;
  while ((result = quorumkit_raft_peer_check_membership(registry->peer, read, &view)) == QUORUMKIT_RAFT_PEER_PENDING) {
    Step(registry);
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

static void Change(struct Registry* registry, const char* names, bool add) {
  for (; *names; ++names) {
    const char voter[] = {*names, '\0'};
    const quorumkit_raft_membership approved = Membership(registry);
    quorumkit_raft_voter_change ticket;
    if (add) {
      Drain(registry, quorumkit_raft_peer_add_voter(registry->peer, Now(), &approved, voter, &ticket));
    } else {
      Drain(registry, quorumkit_raft_peer_remove_voter(registry->peer, Now(), &approved, voter, &ticket));
    }

    quorumkit_raft_commit_position reply;
    quorumkit_raft_peer_result result;
    while ((result = quorumkit_raft_peer_check_change(registry->peer, ticket, &reply)) == QUORUMKIT_RAFT_PEER_PENDING) {
      Step(registry);
    }

    assert(result == QUORUMKIT_RAFT_PEER_OK);
    printf("%s %" PRIu64 " %" PRIu64 "\n", reply.group, reply.position.term, reply.position.index);

    // The view still borrows A, B and C until the next membership read.
    // Using it to add E would drop D from the proposed voter list.
    if (add && *names == 'd') {
      result = quorumkit_raft_peer_add_voter(registry->peer, Now(), &approved, "e", &ticket);
      Effects(registry);
      assert(result == QUORUMKIT_RAFT_PEER_STALE);
      puts("stale abc");
    }
  }
}

static void Post(struct Registry* registry, const char* name) {
  const quorumkit_raft_bytes entry = {(const uint8_t*)name, strlen(name)};
  quorumkit_raft_log_position position;
  Drain(registry, quorumkit_raft_peer_submit(registry->peer, Now(), registry->term, entry, &position));
}

int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IOLBF, 0);

  assert(argc >= 6);
  const bool replay = strcmp(argv[1], "replay") == 0;
  const bool transfer = replay || strcmp(argv[1], "transfer") == 0;
  const bool snapshot = strcmp(argv[1], "snapshot") == 0;
  const bool restore = replay || strcmp(argv[1], "restore") == 0;
  const bool reopen = snapshot || restore || strcmp(argv[1], "reopen") == 0;
  assert(argc == (restore ? 9 : reopen ? 10 : 6));
  const bool leader = strcmp(argv[2], "a") == 0;

  struct Registry registry = {.transfer = transfer};
  const char* voters[] = {"a"};
  quorumkit_raft_peer_options options = {.group = "registry",
                                         .local = argv[2],
                                         .directory = argv[3],
                                         .start = QUORUMKIT_RAFT_REOPEN,
                                         .snapshot_format = transfer ? "padded/1" : "names/1"};
  if (!reopen && leader) {
    options.start = QUORUMKIT_RAFT_BOOTSTRAP;
    options.voters = (quorumkit_raft_peer_names){voters, 1};
  } else if (!reopen) {
    options.start = QUORUMKIT_RAFT_JOIN_AS_LEARNER;
  }

  quorumkit_raft_peer_result result = quorumkit_raft_peer_open(&options, Now(), &registry.peer);

  assert(result == QUORUMKIT_RAFT_PEER_OK);
  Drain(&registry, result);
  quorumkit_raft_transfer_pool* stages = NULL;
  if (!leader && !reopen) {
    const quorumkit_raft_transfer_limits receives = {1, 476 << 20, 6, 500, false};
    assert(quorumkit_raft_transfer_pool_open(&receives, &stages) == QUORUMKIT_RAFT_PEER_OK);
    assert(quorumkit_raft_peer_share_snapshot_installs(registry.peer, stages) == QUORUMKIT_RAFT_PEER_OK);
  }

  assert(quorumkit_raft_peer_connect(registry.peer, argv[4], transfer ? 9000 : 500) == QUORUMKIT_RAFT_PEER_OK);

  if (reopen) {
    // Wait through B's removal or the first edit after the snapshot.
    const quorumkit_raft_commit_position last = {argv[6], {strtoull(argv[7], NULL, 10), strtoull(argv[8], NULL, 10)}};
    while ((result = quorumkit_raft_peer_check_applied(registry.peer, last)) == QUORUMKIT_RAFT_PEER_PENDING) {
      Step(&registry);
    }

    assert(result == QUORUMKIT_RAFT_PEER_OK);
    if (restore) {
      quorumkit_raft_installations loaded;
      assert(quorumkit_raft_peer_installations(registry.peer, &loaded) == QUORUMKIT_RAFT_PEER_OK);
      assert(loaded.reopened == 1 && !loaded.activated);
      CheckImage(&registry, last.position.term, true);
    }
    puts(registry.edits);
    if (restore) {
      while (replay && access(argv[5], F_OK) == 0) {
        Step(&registry);
      }
      assert(!replay || errno == ENOENT);
      quorumkit_raft_peer_close(registry.peer);
      return 0;
    }
  }

  if (leader) {
    quorumkit_raft_peer_view view;
    do {
      Step(&registry);
      assert(quorumkit_raft_peer_inspect(registry.peer, &view) == QUORUMKIT_RAFT_PEER_OK);
    } while (!view.leader_ready);

    registry.term = view.term;
    if (transfer) {
      Post(&registry, "Steve");
      assert(strcmp(registry.edits, "Steve") == 0);
      Capture(&registry);

      Post(&registry, "Shirley");
      Change(&registry, "b", true);
      Membership(&registry);
      Post(&registry, "Gus");
    } else if (reopen) {
      const quorumkit_raft_membership current = Membership(&registry);
      assert(quorumkit_raft_peer_retire("b", argv[9], &current) == QUORUMKIT_RAFT_PEER_OK);

      if (snapshot) Capture(&registry);

      Post(&registry, "Gus");
    } else {
      Post(&registry, "Steve");
      Change(&registry, "bcde", true);
      Post(&registry, "Shirley");
    }
  }

  while (registry.count < (reopen || transfer ? 3 : 2)) {
    Step(&registry);
  }

  if (transfer || snapshot) {
    quorumkit_raft_installations live;
    assert(quorumkit_raft_peer_installations(registry.peer, &live) == QUORUMKIT_RAFT_PEER_OK);
    assert(!live.reopened);
    CheckImage(&registry, transfer ? 2 : registry.term, !leader);
  }

  if (stages) {
    quorumkit_raft_transfer_usage usage;
    assert(quorumkit_raft_transfer_pool_read(stages, &usage) == QUORUMKIT_RAFT_PEER_OK);
    assert(!usage.jobs && !usage.bytes && !usage.waiting);
    // The checked image adds 66 bytes. Each of six packets adds the route too.
    assert(usage.peak_jobs == (transfer ? 1u : 0u));
    assert(usage.peak_bytes == (transfer ? kImageSize + 66 + 6 * (kImageSize + 97) : 0));
    quorumkit_raft_transfer_pool_close(stages);
  }
  puts(registry.edits);

  if (!reopen) {
    while (access(leader && !transfer ? argv[1] : argv[5], F_OK) == 0) {
      Step(&registry);
    }
    assert(errno == ENOENT);

    if (leader && !transfer) {
      Change(&registry, "edcb", false);
      Membership(&registry);
    }
  }

  quorumkit_raft_peer_close(registry.peer);
  return 0;
}
