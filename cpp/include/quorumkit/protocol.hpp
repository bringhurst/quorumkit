#ifndef QUORUMKIT_PROTOCOL_HPP
#define QUORUMKIT_PROTOCOL_HPP

#include <optional>
#include <string>

#include "quorumkit/types.hpp"

namespace quorumkit::protocol {

struct Route {
  std::string group;
  std::string from;
  std::string to;
};

struct VoteRequest {
  Route route;
  uint64_t term;
  LogPosition last_log;
};

struct VoteResponse {
  uint64_t term;
  bool granted;
  std::optional<uint64_t> previous_term;
};

}  // namespace quorumkit::protocol

#endif
