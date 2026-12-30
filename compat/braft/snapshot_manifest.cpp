#include "quorumkit/braft/snapshot_manifest.hpp"

#include <algorithm>
#include <charconv>
#include <set>
#include <string_view>
#include <utility>

#include "peer_lists.hpp"
#include "snapshot_directories.hpp"
#include "snapshot_names.hpp"
#include "storage/proto_file.hpp"
#include "storage_meta.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;

constexpr std::string_view kPrefix = "snapshot_";
constexpr std::size_t kIndexWidth = 20;

std::error_code Corruption() { return std::make_error_code(std::errc::illegal_byte_sequence); }

bool FitsTransferLimits(const SnapshotManifest& manifest) {
  if (manifest.files.size() > kMaxSnapshotFiles) {
    return false;
  }

  std::set<std::string_view> directories;
  auto remaining = kMaxSnapshotNameBytes;
  for (const auto& file : manifest.files) {
    const std::string_view path = file.name;
    if (path.size() > remaining) {
      return false;
    }

    remaining -= path.size();
    std::size_t depth = 1;
    for (auto slash = path.find('/'); slash != path.npos; slash = path.find('/', slash + 1)) {
      directories.insert(path.substr(0, slash));
      if (++depth > kMaxSnapshotPathComponents || directories.size() > kMaxSnapshotDirectories) {
        return false;
      }
    }
  }

  return true;
}

bool ValidManifest(const SnapshotManifest& manifest) {
  if (manifest.term <= 0 || manifest.index <= 0 || !detail::ValidPeers(manifest.peers) ||
      !detail::ValidPeers(manifest.old_peers)) {
    return false;
  }

  std::set<std::string_view> names;
  for (const auto& file : manifest.files) {
    if (!detail::ValidSnapshotPayloadName(file.name) || !names.insert(file.name).second ||
        (file.source && file.source != FileSource::kLocal && file.source != FileSource::kReference)) {
      return false;
    }
  }

  return true;
}

std::error_code DecodeManifest(std::string_view payload, bool remote, SnapshotManifest& manifest) {
  wire::LocalSnapshotMeta message;
  if (payload.size() > kMaxSnapshotManifestBytes ||
      !message.ParseFromArray(payload.data(), static_cast<int>(payload.size())) || !message.has_meta()) {
    return Corruption();
  }

  const auto file_count = static_cast<std::size_t>(message.files_size());
  if (remote && file_count > kMaxSnapshotFiles) {
    return Corruption();
  }

  const auto& meta = message.meta();
  SnapshotManifest decoded{.index = meta.last_included_index(),
                           .term = meta.last_included_term(),
                           .peers = {meta.peers().begin(), meta.peers().end()},
                           .old_peers = {meta.old_peers().begin(), meta.old_peers().end()},
                           .files = {}};

  decoded.files.reserve(file_count);
  for (const auto& file : message.files()) {
    SnapshotFile row{.name = file.name(), .user_meta = {}, .source = {}, .checksum = {}};
    const auto& metadata = file.meta();
    if (metadata.has_user_meta()) {
      row.user_meta = metadata.user_meta();
    }

    if (!remote && metadata.has_source()) {
      row.source = static_cast<FileSource>(metadata.source());
    }

    if (metadata.has_checksum()) {
      row.checksum = metadata.checksum();
    }

    decoded.files.push_back(std::move(row));
  }

  // Older snapshots on disk may exceed the transfer limits.
  if (!ValidManifest(decoded) || (remote && !FitsTransferLimits(decoded))) {
    return Corruption();
  }

  manifest = std::move(decoded);
  return {};
}

std::error_code EncodeManifest(const SnapshotManifest& manifest, bool remote, std::string& output) {
  // Check local writes too so we can send the snapshot after compaction.
  if (!FitsTransferLimits(manifest) || !ValidManifest(manifest)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  wire::LocalSnapshotMeta message;
  auto* meta = message.mutable_meta();
  meta->set_last_included_index(manifest.index);
  meta->set_last_included_term(manifest.term);
  for (const auto& peer : manifest.peers) {
    meta->add_peers(peer);
  }

  for (const auto& peer : manifest.old_peers) {
    meta->add_old_peers(peer);
  }

  for (const auto& file : manifest.files) {
    auto* row = message.add_files();
    row->set_name(file.name);
    if (file.user_meta) {
      row->mutable_meta()->set_user_meta(*file.user_meta);
    }

    if (!remote && file.source) {
      row->mutable_meta()->set_source(static_cast<wire::FileSource>(*file.source));
    }

    if (file.checksum) {
      row->mutable_meta()->set_checksum(*file.checksum);
    }
  }

  if (message.ByteSizeLong() > kMaxSnapshotManifestBytes) {
    return std::make_error_code(std::errc::message_size);
  }

  std::string payload;
  if (!message.SerializeToString(&payload)) {
    return std::make_error_code(std::errc::io_error);
  }

  output = std::move(payload);
  return {};
}

}  // namespace

bool SameSnapshotMetadata(const SnapshotManifest& first, const SnapshotManifest& second) {
  return first.index == second.index && first.term == second.term &&
         std::is_permutation(first.peers.begin(), first.peers.end(), second.peers.begin(), second.peers.end()) &&
         std::is_permutation(first.old_peers.begin(), first.old_peers.end(), second.old_peers.begin(),
                             second.old_peers.end());
}

std::error_code EncodeRemoteSnapshotManifest(const SnapshotManifest& manifest, std::string& payload) {
  return EncodeManifest(manifest, true, payload);
}

std::error_code DecodeRemoteSnapshotManifest(std::string_view payload, SnapshotManifest& manifest) {
  return DecodeManifest(payload, true, manifest);
}

std::error_code LoadSnapshotManifest(const std::filesystem::path& directory, SnapshotManifest& manifest) {
  std::optional<std::string> payload;
  if (auto ec = detail::ReadProtoFile(directory, detail::kSnapshotMetadataName, kMaxSnapshotManifestBytes, payload)) {
    return ec;
  }

  if (!payload) {
    return std::make_error_code(std::errc::no_such_file_or_directory);
  }

  return DecodeManifest(*payload, false, manifest);
}

std::error_code SaveSnapshotManifest(const std::filesystem::path& directory, const SnapshotManifest& manifest) {
  std::string payload;
  if (auto ec = EncodeManifest(manifest, false, payload)) {
    return ec;
  }

  return detail::WriteProtoFile(directory, detail::kSnapshotMetadataName, payload).error;
}

std::error_code detail::ListSnapshots(const std::filesystem::path& storage, SnapshotDirectories& snapshots) {
  SnapshotDirectories directories;
  std::error_code ec;
  std::filesystem::directory_iterator it(storage, ec);
  for (; !ec && it != std::filesystem::directory_iterator{}; it.increment(ec)) {
    const auto name = it->path().filename().string();
    std::string_view digits = name;
    if (!digits.starts_with(kPrefix)) {
      continue;
    }

    digits.remove_prefix(kPrefix.size());
    int64_t index = 0;
    const auto* end = digits.data() + digits.size();
    const auto parsed = std::from_chars(digits.data(), end, index);
    if (digits.size() != kIndexWidth || parsed.ec != std::errc{} || parsed.ptr != end || index <= 0) {
      return Corruption();
    }

    const auto status = it->symlink_status(ec);
    if (ec) {
      return ec;
    }

    if (!std::filesystem::is_directory(status)) {
      return Corruption();
    }

    directories.emplace(index, it->path());
  }

  if (ec) {
    return ec;
  }

  snapshots = std::move(directories);
  return {};
}

std::error_code LoadLatestSnapshot(const std::filesystem::path& storage, std::optional<PublishedSnapshot>& snapshot) {
  detail::SnapshotDirectories directories;
  if (auto ec = detail::ListSnapshots(storage, directories)) {
    return ec;
  }

  if (directories.empty()) {
    snapshot.reset();
    return {};
  }

  const auto& [highest, latest] = *directories.rbegin();
  SnapshotManifest manifest;
  if (auto ec = LoadSnapshotManifest(latest, manifest)) {
    return ec;
  }

  if (manifest.index != highest) {
    return Corruption();
  }

  snapshot = PublishedSnapshot{.directory = latest, .manifest = std::move(manifest)};
  return {};
}

}  // namespace quorumkit::braft
