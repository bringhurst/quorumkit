#ifndef QUORUMKIT_BRAFT_NODE_STARTUP_HPP
#define QUORUMKIT_BRAFT_NODE_STARTUP_HPP

#include <system_error>

namespace quorumkit::braft {

// A braft state machine can implement this interface to clear or prepare
// its local data. The shim calls it with the Raft store open and locked,
// before loading a snapshot or applying the log. An error aborts open.
class NodeStartup {
 public:
  virtual ~NodeStartup() = default;
  virtual std::error_code PrepareApplication() = 0;
};

}  // namespace quorumkit::braft

#endif
