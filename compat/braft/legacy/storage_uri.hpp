#ifndef QUORUMKIT_BRAFT_LEGACY_STORAGE_URI_HPP
#define QUORUMKIT_BRAFT_LEGACY_STORAGE_URI_HPP

#include <brpc/extension.h>
#include <butil/strings/string_piece.h>

#include <algorithm>
#include <cctype>
#include <initializer_list>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace quorumkit::braft::legacy {

template <typename Storage>
struct StorageExtension {
  const Storage* type;
  std::string parameter;
};

template <typename Storage>
std::optional<StorageExtension<Storage>> FindStorageExtension(std::string_view uri,
                                                              brpc::Extension<const Storage>* registry,
                                                              std::initializer_list<std::string_view> builtins) {
  const auto separator = uri.find("://");
  if (separator == std::string_view::npos || uri.find('\0') != std::string_view::npos) {
    return std::nullopt;
  }

  butil::StringPiece protocol(uri.data(), separator);
  protocol.trim_spaces();
  const auto name = protocol.as_string();
  if (name.empty() || std::ranges::find(builtins, name) != builtins.end()) {
    return std::nullopt;
  }

  const auto* type = registry->Find(name.c_str());
  if (!type) {
    return std::nullopt;
  }

  std::string parameter(uri.substr(separator + 3));
  std::erase_if(parameter, [](unsigned char ch) { return std::isspace(ch) != 0; });
  return StorageExtension<Storage>{.type = type, .parameter = std::move(parameter)};
}

}  // namespace quorumkit::braft::legacy

#endif
