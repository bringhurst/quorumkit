#include <lean/lean.h>
#include <stdlib.h>

#include "quorumkit/raft.h"

// What changes when B votes for A? Start at quorumkit_raft_request_vote.
// Lean returns the decision and B's next state together. The handle keeps
// the state. The host must save the term and vote before it sends a reply
// (Raft paper, Figure 2, persistent state).

// Native exports from the pinned Lean toolchain. Object arguments are owned.
lean_obj_res quorumkit_lean_create(uint64_t term, uint8_t has_vote, uint64_t voted_for, uint64_t last_log_term,
                                   uint64_t last_log_index);
lean_obj_res quorumkit_lean_request_vote(lean_obj_arg state, uint64_t term, uint64_t candidate, uint64_t last_log_term,
                                         uint64_t last_log_index);
uint8_t quorumkit_lean_pre_vote(lean_obj_arg state, uint64_t term, uint64_t last_log_term, uint64_t last_log_index);
lean_obj_res quorumkit_lean_begin_campaign(lean_obj_arg state, uint64_t self, uint64_t max_term, lean_obj_arg voters,
                                           lean_obj_arg old_voters);
lean_obj_res quorumkit_lean_begin_pre_campaign(lean_obj_arg state, uint64_t self, uint64_t max_term, uint64_t round,
                                               lean_obj_arg voters, lean_obj_arg old_voters);
lean_obj_res quorumkit_lean_pre_vote_reply(lean_obj_arg state, uint64_t round, uint64_t peer, uint64_t request_term,
                                           uint64_t term, uint8_t granted);
uint64_t quorumkit_lean_pre_vote_term(lean_obj_arg state);
uint64_t quorumkit_lean_pre_vote_round(lean_obj_arg state);
lean_obj_res quorumkit_lean_vote_reply(lean_obj_arg state, uint64_t peer, uint64_t request_term, uint64_t term,
                                       uint8_t granted);
lean_obj_res quorumkit_lean_result_state(lean_obj_arg result);
uint8_t quorumkit_lean_result_granted(lean_obj_arg result);
uint64_t quorumkit_lean_state_term(lean_obj_arg state);
uint8_t quorumkit_lean_state_has_vote(lean_obj_arg state);
uint64_t quorumkit_lean_state_voted_for(lean_obj_arg state);
uint64_t quorumkit_lean_state_last_term(lean_obj_arg state);
uint64_t quorumkit_lean_state_last_index(lean_obj_arg state);
uint8_t quorumkit_lean_state_role(lean_obj_arg state);
lean_obj_res quorumkit_lean_observe_term(lean_obj_arg state, uint64_t term);
lean_obj_res quorumkit_lean_hear_leader(lean_obj_arg state, uint64_t term);
lean_obj_res quorumkit_lean_install_snapshot(lean_obj_arg state, uint64_t committed, uint64_t index, uint64_t term,
                                             uint64_t boundary_term);
lean_obj_res quorumkit_lean_snapshot_state(lean_obj_arg result);
uint8_t quorumkit_lean_snapshot_edit(lean_obj_arg result);
lean_obj_res quorumkit_lean_append_local(lean_obj_arg state, uint64_t max_index);
uint8_t quorumkit_lean_check_change(lean_obj_arg state, uint64_t committed, uint64_t index, uint8_t busy,
                                    uint64_t expected_term, uint64_t expected_index, lean_obj_arg expected_voters);
uint8_t quorumkit_lean_membership_caught_up_through(lean_obj_arg state, uint64_t barrier, lean_obj_arg voters,
                                                    lean_obj_arg peers, lean_obj_arg indexes);
lean_obj_res quorumkit_lean_append_membership(lean_obj_arg state, uint64_t committed, uint64_t max_index,
                                              lean_obj_arg voters);
lean_obj_res quorumkit_lean_membership_committed(lean_obj_arg state, uint64_t committed);
uint8_t quorumkit_lean_configuration_stable(uint64_t configuration_index, uint64_t committed, uint8_t joint);
uint8_t quorumkit_lean_can_lose(lean_obj_arg voters, lean_obj_arg old_voters, lean_obj_arg available, uint64_t losses);
uint8_t quorumkit_lean_has_leader_quorum(lean_obj_arg state, lean_obj_arg contacts);
lean_obj_res quorumkit_lean_check_leader_quorum(lean_obj_arg state, lean_obj_arg contacts);
uint64_t quorumkit_lean_commit_window(lean_obj_arg state, uint64_t committed, uint64_t older, lean_obj_arg peers,
                                      lean_obj_arg indexes);
lean_obj_res quorumkit_lean_append(lean_obj_arg state, uint64_t term, uint64_t base_term, uint64_t base_index,
                                   uint64_t committed, uint64_t prev_term, uint64_t prev_index, uint64_t leader_commit,
                                   lean_obj_arg local_terms, lean_obj_arg incoming_terms);
lean_obj_res quorumkit_lean_append_state(lean_obj_arg result);
uint8_t quorumkit_lean_append_accepted(lean_obj_arg result);
uint64_t quorumkit_lean_append_keep(lean_obj_arg result);
uint64_t quorumkit_lean_append_skip(lean_obj_arg result);
uint64_t quorumkit_lean_append_committed(lean_obj_arg result);
uint64_t quorumkit_lean_append_retry_index(uint64_t next, uint64_t matched, uint64_t follower_next,
                                           uint64_t conflict_next);

struct quorumkit_raft_replica {
  lean_object* state;
};

// Each Lean call consumes a reference, even when it only reads a field.
// Give it another reference if the caller still needs the object.
static lean_obj_arg copy_ref(lean_object* object) {
  lean_inc(object);
  return object;
}

static quorumkit_raft_hard_state hard_state(lean_object* state) {
  return (quorumkit_raft_hard_state){.term = quorumkit_lean_state_term(copy_ref(state)),
                                     .voted_for = quorumkit_lean_state_voted_for(copy_ref(state)),
                                     .has_vote = quorumkit_lean_state_has_vote(copy_ref(state))};
}

static quorumkit_raft_log_position last_log(lean_object* state) {
  return (quorumkit_raft_log_position){.term = quorumkit_lean_state_last_term(copy_ref(state)),
                                       .index = quorumkit_lean_state_last_index(copy_ref(state))};
}

quorumkit_raft_replica* quorumkit_raft_replica_create(quorumkit_raft_hard_state hard_state,
                                                      quorumkit_raft_log_position last_log) {
  if (!quorumkit_initialize()) {
    return NULL;
  }

  quorumkit_raft_replica* replica = malloc(sizeof(*replica));
  if (replica == NULL) {
    return NULL;
  }

  replica->state =
      quorumkit_lean_create(hard_state.term, hard_state.has_vote, hard_state.voted_for, last_log.term, last_log.index);
  return replica;
}

void quorumkit_raft_replica_destroy(quorumkit_raft_replica* replica) {
  if (replica != NULL) {
    lean_dec(replica->state);
    free(replica);
  }
}

bool quorumkit_raft_pre_vote(const quorumkit_raft_replica* replica, uint64_t term,
                             quorumkit_raft_log_position last_log) {
  return quorumkit_lean_pre_vote(copy_ref(replica->state), term, last_log.term, last_log.index);
}

quorumkit_raft_vote_result quorumkit_raft_request_vote(quorumkit_raft_replica* replica,
                                                       quorumkit_raft_vote_request request) {
  lean_object* result = quorumkit_lean_request_vote(replica->state, request.term, request.candidate,
                                                    request.last_log.term, request.last_log.index);

  // Read the grant first. Extracting the new state uses the last reference.
  bool granted = quorumkit_lean_result_granted(copy_ref(result));
  replica->state = quorumkit_lean_result_state(result);

  return (quorumkit_raft_vote_result){.hard_state = hard_state(replica->state), .granted = granted};
}

quorumkit_raft_status quorumkit_raft_get_status(const quorumkit_raft_replica* replica) {
  return (quorumkit_raft_status){.hard_state = hard_state(replica->state),
                                 .last_log = last_log(replica->state),
                                 .role = (quorumkit_raft_role)quorumkit_lean_state_role(copy_ref(replica->state)),
                                 .pre_vote_term = quorumkit_lean_pre_vote_term(copy_ref(replica->state)),
                                 .pre_vote_round = quorumkit_lean_pre_vote_round(copy_ref(replica->state))};
}

// Lean stores one pointer per element after the array header. Check the
// size of that allocation before reading any elements from the caller.
static bool valid_array(const void* data, size_t count) {
  return (count == 0 || data != NULL) && count <= (SIZE_MAX - sizeof(lean_array_object)) / sizeof(void*);
}

// The terms below max_term form a prefix. Count them during the order
// check so the commit call needs no second pass over the suffix.
static bool valid_terms(quorumkit_raft_log_position base, quorumkit_raft_terms terms, uint64_t max_term,
                        uint64_t* older) {
  if ((base.term == 0) != (base.index == 0) || base.term > max_term || terms.count > UINT64_MAX - base.index ||
      !valid_array(terms.data, terms.count)) {
    return false;
  }

  uint64_t previous = base.term;
  uint64_t prefix = 0;
  for (size_t i = 0; i < terms.count; ++i) {
    const uint64_t term = terms.data[i];
    if (term == 0 || term < previous || term > max_term) {
      return false;
    }

    prefix += term < max_term;
    previous = term;
  }

  if (older != NULL) {
    *older = prefix;
  }

  return true;
}

static lean_obj_res make_array(const uint64_t* data, size_t count) {
  lean_object* array = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    lean_array_set_core(array, i, lean_box_uint64(data[i]));
  }

  return array;
}

bool quorumkit_raft_begin_pre_campaign(quorumkit_raft_replica* replica, quorumkit_raft_configuration configuration,
                                       uint64_t self, uint64_t max_term, uint64_t round) {
  if (!valid_array(configuration.voters, configuration.count) ||
      !valid_array(configuration.old_voters, configuration.old_count)) {
    return false;
  }

  lean_object* result = quorumkit_lean_begin_pre_campaign(
      replica->state, self, max_term, round, make_array(configuration.voters, configuration.count),
      make_array(configuration.old_voters, configuration.old_count));
  const bool started = quorumkit_lean_result_granted(copy_ref(result));
  replica->state = quorumkit_lean_result_state(result);
  return started;
}

quorumkit_raft_status quorumkit_raft_receive_pre_vote_reply(quorumkit_raft_replica* replica, uint64_t round,
                                                            quorumkit_raft_vote_reply reply) {
  replica->state =
      quorumkit_lean_pre_vote_reply(replica->state, round, reply.peer, reply.request_term, reply.term, reply.granted);
  return quorumkit_raft_get_status(replica);
}

bool quorumkit_raft_begin_campaign(quorumkit_raft_replica* replica, quorumkit_raft_configuration configuration,
                                   uint64_t self, uint64_t max_term) {
  if (!valid_array(configuration.voters, configuration.count) ||
      !valid_array(configuration.old_voters, configuration.old_count)) {
    return false;
  }

  lean_object* result = quorumkit_lean_begin_campaign(replica->state, self, max_term,
                                                      make_array(configuration.voters, configuration.count),
                                                      make_array(configuration.old_voters, configuration.old_count));
  const bool started = quorumkit_lean_result_granted(copy_ref(result));
  replica->state = quorumkit_lean_result_state(result);
  return started;
}

quorumkit_raft_status quorumkit_raft_receive_vote_reply(quorumkit_raft_replica* replica,
                                                        quorumkit_raft_vote_reply reply) {
  replica->state = quorumkit_lean_vote_reply(replica->state, reply.peer, reply.request_term, reply.term, reply.granted);
  return quorumkit_raft_get_status(replica);
}

quorumkit_raft_status quorumkit_raft_observe_term(quorumkit_raft_replica* replica, uint64_t term) {
  replica->state = quorumkit_lean_observe_term(replica->state, term);
  return quorumkit_raft_get_status(replica);
}

quorumkit_raft_status quorumkit_raft_hear_leader(quorumkit_raft_replica* replica, uint64_t term) {
  replica->state = quorumkit_lean_hear_leader(replica->state, term);
  return quorumkit_raft_get_status(replica);
}

bool quorumkit_raft_install_snapshot(quorumkit_raft_replica* replica, uint64_t committed,
                                     quorumkit_raft_log_position snapshot, uint64_t boundary_term, bool* keep_suffix) {
  const quorumkit_raft_log_position old = last_log(replica->state);
  if (keep_suffix == NULL || committed > old.index || boundary_term > old.term ||
      (boundary_term != 0 && snapshot.index > old.index)) {
    return false;
  }

  lean_object* result =
      quorumkit_lean_install_snapshot(replica->state, committed, snapshot.index, snapshot.term, boundary_term);
  const uint8_t edit = quorumkit_lean_snapshot_edit(copy_ref(result));
  replica->state = quorumkit_lean_snapshot_state(result);
  if (edit != 0) {
    *keep_suffix = edit == 2;
  }

  return edit != 0;
}

bool quorumkit_raft_append_local(quorumkit_raft_replica* replica, uint64_t max_index,
                                 quorumkit_raft_log_position* position) {
  if (position == NULL) {
    return false;
  }

  lean_object* result = quorumkit_lean_append_local(replica->state, max_index);
  const bool appended = quorumkit_lean_result_granted(copy_ref(result));
  replica->state = quorumkit_lean_result_state(result);
  if (appended) {
    *position = last_log(replica->state);
  }

  return appended;
}

static bool valid_matches(const quorumkit_raft_match* matches, size_t count, uint64_t last_index) {
  if (!valid_array(matches, count) || count > SIZE_MAX / sizeof(*matches)) {
    return false;
  }

  for (size_t i = 0; i < count; ++i) {
    if (matches[i].index > last_index) {
      return false;
    }
  }

  return true;
}

static void pack_matches(const quorumkit_raft_match* matches, size_t count, lean_object** peers,
                         lean_object** indexes) {
  *peers = lean_alloc_array(count, count);
  *indexes = lean_alloc_array(count, count);
  for (size_t i = 0; i < count; ++i) {
    lean_array_set_core(*peers, i, lean_box_uint64(matches[i].peer));
    lean_array_set_core(*indexes, i, lean_box_uint64(matches[i].index));
  }
}

quorumkit_raft_change_result quorumkit_raft_check_change(const quorumkit_raft_replica* replica, uint64_t committed,
                                                         uint64_t configuration_index, bool busy,
                                                         quorumkit_raft_change_guard expected) {
  if (replica == NULL || !valid_array(expected.voters, expected.count)) {
    return QUORUMKIT_RAFT_CHANGE_REJECTED;
  }

  return (quorumkit_raft_change_result)quorumkit_lean_check_change(
      copy_ref(replica->state), committed, configuration_index, busy, expected.term, expected.configuration_index,
      make_array(expected.voters, expected.count));
}

bool quorumkit_raft_membership_caught_up(const quorumkit_raft_replica* replica, const uint64_t* voters,
                                         size_t voter_count, const quorumkit_raft_match* matches, size_t match_count) {
  return quorumkit_raft_membership_caught_up_through(replica, last_log(replica->state).index, voters, voter_count,
                                                     matches, match_count);
}

bool quorumkit_raft_membership_caught_up_through(const quorumkit_raft_replica* replica, uint64_t barrier,
                                                 const uint64_t* voters, size_t voter_count,
                                                 const quorumkit_raft_match* matches, size_t match_count) {
  if (!valid_array(voters, voter_count) || !valid_matches(matches, match_count, last_log(replica->state).index)) {
    return false;
  }

  lean_object* peers;
  lean_object* indexes;
  pack_matches(matches, match_count, &peers, &indexes);
  return quorumkit_lean_membership_caught_up_through(copy_ref(replica->state), barrier, make_array(voters, voter_count),
                                                     peers, indexes);
}

bool quorumkit_raft_append_membership(quorumkit_raft_replica* replica, uint64_t committed, uint64_t max_index,
                                      const uint64_t* voters, size_t count, quorumkit_raft_log_position* position) {
  if (position == NULL || !valid_array(voters, count)) {
    return false;
  }

  lean_object* result =
      quorumkit_lean_append_membership(replica->state, committed, max_index, make_array(voters, count));
  const bool appended = quorumkit_lean_result_granted(copy_ref(result));
  replica->state = quorumkit_lean_result_state(result);
  if (appended) {
    *position = last_log(replica->state);
  }

  return appended;
}

quorumkit_raft_status quorumkit_raft_membership_committed(quorumkit_raft_replica* replica, uint64_t committed) {
  replica->state = quorumkit_lean_membership_committed(replica->state, committed);
  return quorumkit_raft_get_status(replica);
}

bool quorumkit_raft_configuration_stable(uint64_t configuration_index, uint64_t committed, bool joint) {
  return quorumkit_initialize() && quorumkit_lean_configuration_stable(configuration_index, committed, joint);
}

bool quorumkit_raft_can_lose(quorumkit_raft_configuration configuration, const uint64_t* available, size_t count,
                             uint64_t losses) {
  if (!valid_array(configuration.voters, configuration.count) ||
      !valid_array(configuration.old_voters, configuration.old_count) || !valid_array(available, count) ||
      !quorumkit_initialize()) {
    return false;
  }

  return quorumkit_lean_can_lose(make_array(configuration.voters, configuration.count),
                                 make_array(configuration.old_voters, configuration.old_count),
                                 make_array(available, count), losses);
}

bool quorumkit_raft_has_leader_quorum(const quorumkit_raft_replica* replica, const uint64_t* contacts, size_t count,
                                      bool* has_quorum) {
  if (replica == NULL || has_quorum == NULL || !valid_array(contacts, count)) {
    return false;
  }

  *has_quorum = quorumkit_lean_has_leader_quorum(copy_ref(replica->state), make_array(contacts, count));
  return true;
}

bool quorumkit_raft_check_leader_quorum(quorumkit_raft_replica* replica, const uint64_t* contacts, size_t count,
                                        quorumkit_raft_status* status) {
  if (status == NULL || !valid_array(contacts, count)) {
    return false;
  }

  replica->state = quorumkit_lean_check_leader_quorum(replica->state, make_array(contacts, count));
  *status = quorumkit_raft_get_status(replica);
  return true;
}

bool quorumkit_raft_leader_commit(const quorumkit_raft_replica* replica, quorumkit_raft_log_position committed,
                                  quorumkit_raft_terms terms, const quorumkit_raft_match* matches, size_t count,
                                  uint64_t* index) {
  const quorumkit_raft_status status = quorumkit_raft_get_status(replica);
  uint64_t older;
  if (index == NULL || !valid_terms(committed, terms, status.hard_state.term, &older) ||
      !valid_matches(matches, count, status.last_log.index)) {
    return false;
  }

  const uint64_t last_term = terms.count == 0 ? committed.term : terms.data[terms.count - 1];
  if (committed.index + terms.count != status.last_log.index || last_term != status.last_log.term) {
    return false;
  }

  lean_object* peers;
  lean_object* indexes;
  pack_matches(matches, count, &peers, &indexes);

  // The last index in the replica closes this window. Recompute its
  // start on every call because a new leader can replace the suffix.
  *index = quorumkit_lean_commit_window(copy_ref(replica->state), committed.index, older, peers, indexes);
  return true;
}

static bool valid_append(const quorumkit_raft_replica* replica, quorumkit_raft_log_view log,
                         quorumkit_raft_append_request request) {
  const uint64_t term = quorumkit_lean_state_term(copy_ref(replica->state));
  if (request.term == 0 || !valid_terms(log.base, log.terms, term, NULL) ||
      !valid_terms(request.previous, request.terms, request.term, NULL)) {
    return false;
  }

  const quorumkit_raft_log_position last = last_log(replica->state);
  const uint64_t local_term = log.terms.count == 0 ? log.base.term : log.terms.data[log.terms.count - 1];
  return log.base.index + log.terms.count == last.index && local_term == last.term && log.committed >= log.base.index &&
         log.committed <= last.index;
}

static lean_object* append(lean_object* state, quorumkit_raft_log_view log, quorumkit_raft_append_request request,
                           quorumkit_raft_append_result* result) {
  lean_object* next =
      quorumkit_lean_append(state, request.term, log.base.term, log.base.index, log.committed, request.previous.term,
                            request.previous.index, request.leader_commit, make_array(log.terms.data, log.terms.count),
                            make_array(request.terms.data, request.terms.count));
  state = quorumkit_lean_append_state(copy_ref(next));
  *result = (quorumkit_raft_append_result){.hard_state = hard_state(state),
                                           .last_log = last_log(state),
                                           .accepted = quorumkit_lean_append_accepted(copy_ref(next)),
                                           .keep = quorumkit_lean_append_keep(copy_ref(next)),
                                           .skip = quorumkit_lean_append_skip(copy_ref(next)),
                                           .committed = quorumkit_lean_append_committed(next)};
  return state;
}

bool quorumkit_raft_append_entries(quorumkit_raft_replica* replica, quorumkit_raft_log_view log,
                                   quorumkit_raft_append_request request, quorumkit_raft_append_result* result) {
  if (result == NULL || !valid_append(replica, log, request)) {
    return false;
  }

  replica->state = append(replica->state, log, request, result);
  return true;
}

uint64_t quorumkit_raft_append_retry_index(uint64_t next, uint64_t matched, uint64_t follower_next,
                                           uint64_t conflict_next) {
  if (matched >= next || !quorumkit_initialize()) {
    return 0;
  }

  return quorumkit_lean_append_retry_index(next, matched, follower_next, conflict_next);
}

quorumkit_raft_replica* quorumkit_raft_prepare_append(const quorumkit_raft_replica* replica,
                                                      quorumkit_raft_log_view log,
                                                      quorumkit_raft_append_request request,
                                                      quorumkit_raft_append_result* result) {
  if (result == NULL || !valid_append(replica, log, request)) {
    return NULL;
  }

  quorumkit_raft_replica* prepared = malloc(sizeof(*prepared));
  if (prepared != NULL) {
    prepared->state = append(copy_ref(replica->state), log, request, result);
  }

  return prepared;
}
