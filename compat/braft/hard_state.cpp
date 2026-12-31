#include "hard_state_codec.hpp"
#include "storage/proto_file.hpp"
#include "storage_meta.pb.h"

namespace quorumkit::braft {
namespace {

constexpr char kFileName[] = "raft_meta";
constexpr std::string_view kNoPeer = "0.0.0.0:0:0";
constexpr std::string_view kNoPeerWithRole = "0.0.0.0:0:0:0";

bool IsVote(std::string_view peer) { return peer != kNoPeer && peer != kNoPeerWithRole; }

bool IsPeerString(std::string_view peer) { return !peer.empty() && peer.find('\0') == std::string_view::npos; }

}  // namespace

std::error_code detail::DecodeHardState(const std::string& payload, HardState& state) {
  compat::wire::StableMeta meta;
  if (payload.size() > kMaxHardStateBytes || !meta.ParseFromString(payload) || meta.term() < 0 ||
      !IsPeerString(meta.votedfor())) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  state = HardState{.term = meta.term(), .voted_for = std::nullopt};
  if (IsVote(meta.votedfor())) {
    state.voted_for = meta.votedfor();
  }

  return {};
}

std::error_code detail::EncodeHardState(const HardState& state, std::string& payload) {
  if (state.term < 0 || (state.voted_for && (!IsVote(*state.voted_for) || !IsPeerString(*state.voted_for)))) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  compat::wire::StableMeta meta;
  meta.set_term(state.term);
  meta.set_votedfor(state.voted_for ? *state.voted_for : std::string{kNoPeer});
  if (meta.ByteSizeLong() > kMaxHardStateBytes) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (!meta.SerializeToString(&payload)) {
    return std::make_error_code(std::errc::io_error);
  }

  return {};
}

std::error_code detail::ReadHardStateFile(const std::filesystem::path& directory, std::optional<HardState>& state) {
  std::optional<std::string> payload;
  if (auto ec = ReadProtoFile(directory, kFileName, kMaxHardStateBytes, payload)) {
    return ec;
  }

  state.reset();
  if (payload) {
    HardState decoded;
    if (auto ec = DecodeHardState(*payload, decoded)) {
      return ec;
    }

    state = std::move(decoded);
  }

  return {};
}

std::error_code LoadHardState(const std::filesystem::path& directory, HardState& state) {
  std::optional<HardState> stored;
  if (auto ec = detail::ReadHardStateFile(directory, stored)) {
    return ec;
  }

  state = std::move(stored).value_or(HardState{});
  return {};
}

std::error_code SaveHardState(const std::filesystem::path& directory, const HardState& state) {
  std::string payload;
  if (auto ec = detail::EncodeHardState(state, payload)) {
    return ec;
  }

  return detail::WriteProtoFile(directory, kFileName, payload).error;
}

}  // namespace quorumkit::braft
