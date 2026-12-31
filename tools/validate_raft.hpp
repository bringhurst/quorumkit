// Run a trusted decoder on a checked Raft image. The caller keeps its
// bytes alive and ignores SIGPIPE until the child has exited.
#pragma once

#include <chrono>
#include <filesystem>

#include "image.hpp"

namespace quorumkit::tools {

enum class Validation { kAccepted, kRejected, kIncomplete, kUnavailable };

Validation ValidateRaft(const std::filesystem::path& program, const raft::peer::ImageView& view,
                        std::chrono::steady_clock::time_point end);

}  // namespace quorumkit::tools
