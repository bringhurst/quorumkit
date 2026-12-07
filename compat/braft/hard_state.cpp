#include "quorumkit/braft/hard_state.hpp"

#include <string_view>

#include "proto_file.hpp"
#include "storage_meta.pb.h"

namespace quorumkit::braft {
namespace {

constexpr char kFileName[] = "raft_meta";
constexpr std::string_view kNoPeer = "0.0.0.0:0:0";
constexpr std::string_view kNoPeerWithRole = "0.0.0.0:0:0:0";
constexpr std::size_t kMaxPayload = 4096;

bool IsVote(std::string_view peer) { return peer != kNoPeer && peer != kNoPeerWithRole; }

bool IsPeerString(std::string_view peer) { return !peer.empty() && peer.find('\0') == std::string_view::npos; }

}  // namespace

std::error_code LoadHardState(const std::filesystem::path& directory, HardState& state) {
  std::optional<std::string> payload;
  if (auto ec = detail::ReadProtoFile(directory, kFileName, kMaxPayload, payload)) {
    return ec;
  }

  if (!payload) {
    state = {};
    return {};
  }

  compat::wire::StableMeta meta;
  if (!meta.ParseFromString(*payload) || meta.term() < 0 || !IsPeerString(meta.votedfor())) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  state = HardState{.term = meta.term(), .voted_for = std::nullopt};
  if (IsVote(meta.votedfor())) {
    state.voted_for = meta.votedfor();
  }

  return {};
}

std::error_code SaveHardState(const std::filesystem::path& directory, const HardState& state) {
  if (state.term < 0 || (state.voted_for && (!IsVote(*state.voted_for) || !IsPeerString(*state.voted_for)))) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  compat::wire::StableMeta meta;
  meta.set_term(state.term);
  meta.set_votedfor(state.voted_for ? *state.voted_for : std::string{kNoPeer});
  if (meta.ByteSizeLong() > kMaxPayload) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  std::string payload;
  if (!meta.SerializeToString(&payload)) {
    return std::make_error_code(std::errc::io_error);
  }

  return detail::WriteProtoFile(directory, kFileName, payload);
}

}  // namespace quorumkit::braft
