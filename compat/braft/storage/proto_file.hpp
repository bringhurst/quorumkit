#ifndef QUORUMKIT_BRAFT_PROTO_FILE_HPP
#define QUORUMKIT_BRAFT_PROTO_FILE_HPP

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

namespace quorumkit::braft::detail {

// braft's ProtobufFile stores a big-endian length followed by the message.
// The directory must exist. A missing file is not a read error.
std::error_code ReadProtoFile(const std::filesystem::path& directory, const char* name, std::size_t max_size,
                              std::optional<std::string>& payload);
std::error_code WriteProtoFile(const std::filesystem::path& directory, const char* name, std::string_view payload);

}  // namespace quorumkit::braft::detail

#endif
