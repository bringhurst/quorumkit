// Which file and offset does a receiver need next? Keep one cursor per
// download. The blocking worker and the virtual clock use the same steps.
#pragma once

#include <optional>
#include <set>

#include "snapshot_chunks.hpp"
#include "storage/file.hpp"

namespace quorumkit::braft::detail {

class SnapshotCursor final {
 public:
  enum class Phase { kManifest, kOpen, kRange, kClose, kSeal, kReady, kFailed, kTaken };

  SnapshotCursor(std::filesystem::path storage, const SnapshotManifest* expected, int64_t reader_id,
                 SnapshotDownloadOptions options);
  ~SnapshotCursor();

  // Without a retry callback one step makes at most one file request.
  // On EAGAIN the scheduler can run another attempt at the same offset.
  [[nodiscard]] std::error_code Step(const StagedSnapshot::Fetch& fetch,
                                     const StagedSnapshot::WaitForRetry& retry = {});
  [[nodiscard]] Phase Next() const { return phase_; }
  [[nodiscard]] uint64_t Offset() const { return position_.offset; }
  [[nodiscard]] std::size_t FileIndex() const { return file_; }
  [[nodiscard]] std::unique_ptr<StagedSnapshot> Take();

 private:
  class LocalFiles;
  std::error_code Manifest(const SnapshotChunks& reader);
  std::error_code Open();
  std::error_code Range(const SnapshotChunks& reader);
  std::error_code Close();
  std::error_code Seal();
  void NextFile();

  std::filesystem::path storage_;
  std::optional<SnapshotManifest> expected_;
  int64_t reader_id_;
  SnapshotDownloadOptions options_;
  uint64_t remaining_;
  Phase phase_ = Phase::kManifest;
  std::unique_ptr<StagedSnapshot> stage_;
  std::unique_ptr<LocalFiles> local_;
  std::set<std::filesystem::path> directories_;
  std::size_t file_ = 0;
  SnapshotChunks::Position position_;
  File output_{-1};
};

}  // namespace quorumkit::braft::detail
