#ifndef QUORUMKIT_BRAFT_APPEND_LIMITS_HPP
#define QUORUMKIT_BRAFT_APPEND_LIMITS_HPP

#include <google/protobuf/message.h>

#include "quorumkit/braft/append_entries.hpp"

namespace quorumkit::braft::detail {

// The RPC service uses a dynamic message. The decoder uses the generated
// type. Both have the AppendEntriesRequest schema.
[[nodiscard]] bool FitsAppendLimits(const google::protobuf::Message& request, std::size_t attachment_bytes,
                                    AppendEntriesLimits limits);

}  // namespace quorumkit::braft::detail

#endif
