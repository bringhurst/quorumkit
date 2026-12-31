// Restore into a fresh, private directory. A missing final part or an
// application refusal destroys the stage and cannot earn a receipt.
#include <fcntl.h>

#include <algorithm>
#include <stdexcept>

#include "digest.hpp"
#include "file_table.hpp"
#include "files.hpp"
#include "quorumkit/braft/snapshot_download.hpp"
#include "snapshot_names.hpp"
#include "spool.hpp"

namespace quorumkit::backup {
namespace {

namespace fs = std::filesystem;
using raft::peer::CheckDriver;

// Read and check the complete mapping before opening any application
// path. The mapping can span several authenticated parts. A payload can
// begin anywhere in the last part containing metadata.
class Extraction {
 public:
  Extraction(const Plan& plan, const FileCut& cut, const fs::path& root, Deadline deadline)
      : source_(plan.source),
        cut_(cut),
        directory_(root),
        deadline_(deadline),
        mapping_size_(plan.image_bytes - cut.payload_bytes) {}

  void Write(std::span<const char> block) {
    if (mapping_.size() < mapping_size_) {
      const auto size = std::min(block.size(), mapping_size_ - mapping_.size());
      mapping_.append(block.data(), size);
      block = block.subspan(size);
      if (mapping_.size() != mapping_size_) return;
      table_ = detail::DecodeTable(source_, cut_, mapping_);
      Next();
    }

    payload_.Add({block.data(), block.size()});
    while (!block.empty()) {
      deadline_.Check();
      if (file_.Get() < 0 || !remaining_) throw std::runtime_error("Uncovered snapshot bytes");
      const auto size = std::min<uint64_t>(remaining_, block.size());
      CheckDriver(storage::WriteAll(file_.Get(), block.first(size)));
      block = block.subspan(size);
      remaining_ -= size;
      if (!remaining_) Next();
    }
  }

  braft::SnapshotManifest Finish() {
    if (mapping_.size() != mapping_size_ || file_.Get() >= 0 || remaining_ || next_ != cut_.files ||
        payload_.Finish() != table_.payload) {
      throw std::runtime_error("Incomplete file archive");
    }

    // On a case-insensitive volume a payload can alias a metadata name
    // even though their spellings differ. SealLocal would replace it.
    const auto metadata = directory_ / braft::detail::kSnapshotMetadataName;
    if (fs::exists(metadata) || fs::exists(metadata.string() + ".quorumkit.tmp") ||
        fs::exists(metadata.string() + ".tmp")) {
      throw std::runtime_error("Snapshot payload occupies a metadata name");
    }
    return std::move(table_.snapshot);
  }

 private:
  void Next() {
    // Empty files still get a name. Finish them even when the final
    // payload byte arrived in the previous call. SealLocal syncs every
    // closed file and its parents before the application can inspect it.
    if (file_.Get() >= 0) CheckDriver(file_.CloseWriter());
    while (next_ < table_.lengths.size()) {
      deadline_.Check();
      const auto path = directory_ / table_.snapshot.files[next_].name;
      fs::create_directories(path.parent_path());
      file_ = storage::File(open(path.c_str(), O_CREAT | O_EXCL | O_WRONLY | O_NOFOLLOW | O_CLOEXEC, 0600));
      if (file_.Get() < 0) throw std::system_error(storage::SysError());
      remaining_ = table_.lengths[next_++];
      if (remaining_) return;
      CheckDriver(file_.CloseWriter());
    }
  }

  const Source& source_;
  const FileCut& cut_;
  const fs::path& directory_;
  Deadline deadline_;
  const size_t mapping_size_;
  std::string mapping_;
  detail::FileTable table_{};
  detail::DigestStream payload_;
  storage::File file_{-1};
  size_t next_ = 0;
  uint64_t remaining_ = 0;
};

}  // namespace

void FileArchive::Verify(const Plan& plan, Protection protection, Destination& remote, Deadline deadline,
                         const CheckFiles& load) const {
  deadline.Check();
  plan.Check();
  const auto* files = std::get_if<FileCut>(&plan.cut);
  if (!files || !load) throw std::invalid_argument("Expected an application file loader and a braft file set");

  // Include the disk manifest, all parent directories and the last
  // rounded block of each file. No new name can replace a live voter.
  const auto blocks = files->files + braft::kMaxSnapshotDirectories + 2;
  const auto lease = ReserveParts(scratch_, plan.source, budget_, plan.image_bytes, blocks);
  std::error_code error;
  auto stage = braft::StagedSnapshot::BeginLocal(scratch_, error);
  CheckDriver(error);
  Extraction candidate(plan, *files, stage->Directory(), deadline);
  detail::VerifyStream(plan, protection, remote, deadline,
                       [&](std::span<const char> block) { candidate.Write(block); });
  CheckDriver(stage->SealLocal(candidate.Finish()));
  deadline.Check();

  braft::SnapshotManifest restored;
  CheckDriver(braft::LoadSnapshotManifest(stage->Directory(), restored));
  load(stage->Directory(), restored);
  deadline.Check();
}

Receipt FileArchive::Confirm(const Inventory& inventory, const Plan& plan, Protection protection, Destination& remote,
                             Deadline deadline, const CheckFiles& load) const {
  if (!inventory.Matches(plan)) throw std::invalid_argument("Wrong file archive inventory");
  Verify(plan, protection, remote, deadline, load);
  return inventory.Record(plan);
}

}  // namespace quorumkit::backup
