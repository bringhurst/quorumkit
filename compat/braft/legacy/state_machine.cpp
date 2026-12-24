#include "state_machine.hpp"

#include <cerrno>
#include <limits>

namespace braft {

// Keep the layout in the application's header. The iterator points to the
// one committed entry that the replica worker is applying.
class IteratorImpl final {
 public:
  quorumkit::raft::LogPosition position;
  const butil::IOBuf& data;
  Closure* done;
  bool consumed = false;
  bool gave_closure = false;
  butil::Status status;
};

class FSMCaller final {
 public:
  static void Apply(StateMachine& machine, IteratorImpl& state) {
    Iterator iter(&state);
    machine.on_apply(iter);
  }
};

void Iterator::next() {
  if (valid()) {
    _impl->consumed = true;
  }
}

bool Iterator::valid() const { return !_impl->consumed && _impl->status.ok(); }

int64_t Iterator::index() const {
  return static_cast<int64_t>(_impl->position.index) + (_impl->consumed && _impl->status.ok());
}

int64_t Iterator::term() const { return static_cast<int64_t>(_impl->position.term); }

const butil::IOBuf& Iterator::data() const { return _impl->data; }

Closure* Iterator::done() const {
  if (!valid() || !_impl->done) {
    return nullptr;
  }

  _impl->gave_closure = true;
  return _impl->done;
}

void Iterator::set_error_and_rollback(size_t ntail, const butil::Status* status) {
  // The node must fail the completion for the rolled back entry, even
  // if the application used done() while applying it.
  _impl->gave_closure = false;

  if (ntail != 1) {
    _impl->status.set_error(ESTATEMACHINE, "Cannot roll back across apply callbacks");
    return;
  }

  _impl->status.set_error(ESTATEMACHINE, "%s", status ? status->error_cstr() : "State machine apply failed");
}

StateMachine::~StateMachine() = default;

void StateMachine::on_shutdown() {}

void StateMachine::on_snapshot_save(SnapshotWriter*, Closure* done) {
  done->status().set_error(ENOSYS, "State machine does not save snapshots");
  done->Run();
}

int StateMachine::on_snapshot_load(SnapshotReader*) { return -1; }

void StateMachine::on_leader_start(int64_t) {}

void StateMachine::on_leader_stop(const butil::Status&) {}

void StateMachine::on_error(const Error&) {}

void StateMachine::on_configuration_committed(const Configuration&) {}

void StateMachine::on_configuration_committed(const Configuration& voters, int64_t) {
  on_configuration_committed(voters);
}

void StateMachine::on_stop_following(const LeaderChangeContext&) {}

void StateMachine::on_start_following(const LeaderChangeContext&) {}

}  // namespace braft

namespace quorumkit::braft::legacy {

ApplyResult ApplyOne(::braft::StateMachine& machine, raft::LogPosition position, const butil::IOBuf& data,
                     ::braft::Closure* done) {
  constexpr auto max = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
  if (position.index == 0 || position.index >= max || position.term == 0 || position.term > max) {
    return {.status = {EINVAL, "Invalid position for braft apply"}};
  }

  ::braft::IteratorImpl state{.position = position, .data = data, .done = done, .status = {}};
  ::braft::FSMCaller::Apply(machine, state);
  if (!state.consumed && state.status.ok()) {
    state.status.set_error(::braft::ESTATEMACHINE, "State machine returned before consuming the entry");
  }

  return {.status = state.status, .gave_closure_to_application = state.gave_closure};
}

}  // namespace quorumkit::braft::legacy
