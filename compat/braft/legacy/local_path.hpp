#ifndef QUORUMKIT_BRAFT_LEGACY_LOCAL_PATH_HPP
#define QUORUMKIT_BRAFT_LEGACY_LOCAL_PATH_HPP

#include <filesystem>
#include <optional>
#include <string_view>

namespace quorumkit::braft::legacy {

inline std::optional<std::filesystem::path> LocalPath(std::string_view uri, std::string_view scheme = "local://") {
  if (!uri.starts_with(scheme) || uri.size() == scheme.size() || uri.find('\0') != std::string_view::npos) {
    return std::nullopt;
  }

  std::filesystem::path path(uri.substr(scheme.size()));
  while (path != path.root_path() && !path.has_filename()) {
    path = path.parent_path();
  }

  if (!path.has_filename() || path.filename() == "." || path.filename() == "..") {
    return std::nullopt;
  }

  return path;
}

inline std::filesystem::path SnapshotStagePath(std::filesystem::path log) {
  log += ".snapshot-stage";
  return log;
}

inline std::filesystem::path StandardStorageRoot(const std::filesystem::path& log, const std::filesystem::path& meta,
                                                 const std::filesystem::path& snapshot) {
  const auto root = log.parent_path();
  if (root.empty() || log.filename() != "log" || meta != root / "raft_meta" ||
      (!snapshot.empty() && snapshot != root / "snapshot")) {
    return {};
  }

  return root;
}

}  // namespace quorumkit::braft::legacy

#endif
