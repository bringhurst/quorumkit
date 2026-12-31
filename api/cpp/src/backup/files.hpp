// Which copy of the band register did the worker read? Reserve the
// queue first. Pin the exact published braft directory under its owner's
// lease. The worker must finish the local copy before any remote call.
#pragma once

#include "quorumkit/braft/snapshot_files.hpp"
#include "receipt.hpp"

namespace quorumkit::backup {

using CheckFiles = std::function<void(const std::filesystem::path&, const braft::SnapshotManifest&)>;

class FileJob {
 public:
  FileJob(std::filesystem::path spool, Source source, Budget budget, uint64_t max_payload);

  // The owner checks the source instance and selects a published image
  // of its applied state. A replacement cannot change the reader's files.
  void Pin(const braft::PublishedSnapshot& selected);

  // The callback checks the pinned files read-only. Throw on failure.
  // Release the pin before publishing the private queue marker.
  void Finish(const CheckFiles& check, Deadline deadline);

 private:
  std::filesystem::path spool_;
  Source source_;
  uint64_t limit_;
  storage::File lease_;
  std::unique_ptr<braft::SnapshotFiles> reader_;
  braft::PublishedSnapshot pinned_{};
};

// Give the worker a private scratch directory and a separate restore
// budget. Check the application on a staged file set and discard it on
// return. Stock bootstrap is a separate procedure for all new members.
class FileArchive {
 public:
  static Plan Prepare(const std::filesystem::path& spool, const Source& source, Budget budget, uint64_t captured_ms,
                      Protection protection, Deadline deadline);

  FileArchive(std::filesystem::path scratch, Budget budget) : scratch_(std::move(scratch)), budget_(budget) {}
  void Verify(const Plan& plan, Protection protection, Destination& remote, Deadline deadline,
              const CheckFiles& load) const;
  Receipt Confirm(const Inventory& inventory, const Plan& plan, Protection protection, Destination& remote,
                  Deadline deadline, const CheckFiles& load) const;

 private:
  std::filesystem::path scratch_;
  Budget budget_;
};

}  // namespace quorumkit::backup
