#include "quorumkit/braft/log_metadata.hpp"

#include "storage/proto_file.hpp"
#include "storage_meta.pb.h"

namespace quorumkit::braft {
namespace {

constexpr char kFileName[] = "log_meta";
constexpr std::size_t kMaxPayload = 4096;

}  // namespace

std::error_code LoadFirstLogIndex(const std::filesystem::path& directory, std::optional<int64_t>& index) {
  std::optional<std::string> payload;
  if (auto ec = detail::ReadProtoFile(directory, kFileName, kMaxPayload, payload)) {
    return ec;
  }

  if (!payload) {
    index.reset();
    return {};
  }

  compat::wire::LogMeta meta;
  if (!meta.ParseFromString(*payload) || meta.first_log_index() < 1) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  index = meta.first_log_index();
  return {};
}

std::error_code SaveFirstLogIndex(const std::filesystem::path& directory, int64_t index) {
  if (index < 1) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  compat::wire::LogMeta meta;
  meta.set_first_log_index(index);
  std::string payload;
  if (!meta.SerializeToString(&payload)) {
    return std::make_error_code(std::errc::io_error);
  }

  return detail::WriteProtoFile(directory, kFileName, payload).error;
}

}  // namespace quorumkit::braft
