#ifndef QUORUMKIT_BRAFT_LEGACY_METADATA_PATHS_HPP
#define QUORUMKIT_BRAFT_LEGACY_METADATA_PATHS_HPP

#include <utility>

#include "local_path.hpp"

namespace quorumkit::braft::legacy {

struct MetaPaths {
  std::filesystem::path primary;
  std::filesystem::path mixed_db{};
  bool uses_leveldb = false;
};

inline std::optional<MetaPaths> ParseMetaPaths(std::string_view uri) {
  if (auto path = LocalPath(uri)) {
    return MetaPaths{.primary = std::move(*path)};
  }

  if (auto path = LocalPath(uri, "local-merged://")) {
    return MetaPaths{.primary = std::move(*path), .uses_leveldb = true};
  }

  constexpr std::string_view prefix = "local-mixed://merged_path=";
  constexpr std::string_view separator = "&&single_path=";
  const auto split = uri.find(separator, prefix.size());
  if (!uri.starts_with(prefix) || split == uri.npos) {
    return std::nullopt;
  }

  auto db = LocalPath(uri.substr(prefix.size(), split - prefix.size()), "");
  auto flat = LocalPath(uri.substr(split + separator.size()), "");
  if (!db || !flat) {
    return std::nullopt;
  }

  return MetaPaths{.primary = std::move(*flat), .mixed_db = std::move(*db), .uses_leveldb = true};
}

}  // namespace quorumkit::braft::legacy

#endif
