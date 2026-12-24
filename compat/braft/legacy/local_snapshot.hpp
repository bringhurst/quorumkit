#ifndef QUORUMKIT_BRAFT_LEGACY_LOCAL_SNAPSHOT_HPP
#define QUORUMKIT_BRAFT_LEGACY_LOCAL_SNAPSHOT_HPP

#include <mutex>
#include <stop_token>
#include <utility>

#include "../storage/file.hpp"
#include "quorumkit/braft/snapshot_download.hpp"
#include "snapshot.hpp"
#include "snapshot_throttle.hpp"

namespace quorumkit::braft::legacy {

class LocalSnapshots;

class Writer final : public ::braft::SnapshotWriter {
 public:
  explicit Writer(const std::filesystem::path& directory) : directory_(directory.string()) {}
  Writer(LocalSnapshots* owner, std::unique_ptr<StagedSnapshot> stage)
      : directory_(stage->Directory().string()), owner_(owner), stage_(std::move(stage)) {}

  std::string get_path() override { return directory_; }
  void list_files(std::vector<std::string>* names) override;
  int get_file_meta(const std::string& name, google::protobuf::Message* result) override;
  int save_meta(const ::braft::SnapshotMeta& meta) override;
  int add_file(const std::string& name, const google::protobuf::Message* metadata) override;
  int remove_file(const std::string& name) override;

  std::vector<SnapshotFile> TakeFiles() { return std::move(manifest_.files); }
  LocalSnapshots* Owner() const { return owner_; }
  StagedSnapshot& Stage() { return *stage_; }
  [[nodiscard]] std::error_code Seal() { return stage_->SealLocal(std::move(manifest_)); }

 private:
  std::string directory_;
  SnapshotManifest manifest_{};
  LocalSnapshots* owner_ = nullptr;
  std::unique_ptr<StagedSnapshot> stage_;
};

class Reader final : public ::braft::SnapshotReader {
 public:
  Reader(const std::filesystem::path& directory, const SnapshotManifest& manifest)
      : directory_(directory.string()), manifest_(manifest) {}
  Reader(LocalSnapshots* owner, PublishedSnapshot snapshot, detail::File lock, butil::EndPoint address,
         std::shared_ptr<const SnapshotRateLimit> rate)
      : directory_(snapshot.directory.string()),
        manifest_(std::move(snapshot.manifest)),
        owner_(owner),
        lock_(std::move(lock)),
        address_(address),
        rate_(std::move(rate)) {}

  std::string get_path() override { return directory_; }
  void list_files(std::vector<std::string>* names) override;
  int get_file_meta(const std::string& name, google::protobuf::Message* result) override;
  int load_meta(::braft::SnapshotMeta* result) override;
  std::string generate_uri_for_copy() override;

  LocalSnapshots* Owner() const { return owner_; }
  const SnapshotManifest& Manifest() const { return manifest_; }

 private:
  std::string directory_;
  SnapshotManifest manifest_;
  LocalSnapshots* owner_ = nullptr;
  detail::File lock_{-1};
  butil::EndPoint address_;
  std::shared_ptr<const SnapshotRateLimit> rate_;
  std::mutex export_mutex_;
  SnapshotExport exported_;
};

class LocalSnapshots final : public ::braft::SnapshotStorage {
 public:
  using ReaderFactory = ::braft::SnapshotReader* (*)(std::unique_ptr<Reader>);

  explicit LocalSnapshots(std::filesystem::path path) : path_(std::move(path)) {}

  int init() override { return Init(nullptr); }
  int Init(ReaderFactory factory);

  ::braft::SnapshotWriter* create() override { return CreateWriter().release(); }
  std::unique_ptr<Writer> CreateWriter();
  int close(::braft::SnapshotWriter* writer) override;
  int CloseWriter(Writer& writer);

  ::braft::SnapshotReader* open() override { return OpenAt({}); }
  ::braft::SnapshotReader* OpenAt(butil::EndPoint address);
  int close(::braft::SnapshotReader* reader) override;

  ::braft::SnapshotReader* copy_from(const std::string& uri) override;
  ::braft::SnapshotCopier* start_to_copy_from(const std::string& uri) override { return StartCopy(uri, {}); }
  int close(::braft::SnapshotCopier* copier) override;
  ::braft::SnapshotCopier* StartCopy(const std::string& uri, butil::EndPoint address);

  int set_filter_before_copy_remote() override;
  int set_snapshot_throttle(::braft::SnapshotThrottle* throttle) override;
  int set_file_system_adaptor(::braft::FileSystemAdaptor* fs) override;
  ::braft::SnapshotStorage* new_instance(const std::string& path) const override;
  butil::Status gc_instance(const std::string& path) const override;

 private:
  class Copier;

  ::braft::SnapshotReader* WrapReader(std::unique_ptr<Reader> reader) const;
  std::unique_ptr<Reader> OpenLatest(butil::EndPoint address);
  std::error_code Publish(StagedSnapshot& stage);
  std::error_code FinishCopy(StagedSnapshot& stage, std::stop_token stop, butil::EndPoint address,
                             ::braft::SnapshotReader*& reader);
  int Ready() const;
  std::error_code PruneOld();

  std::filesystem::path path_;
  std::mutex mutex_;
  std::vector<detail::File> locks_;
  scoped_refptr<::braft::SnapshotThrottle> throttle_;
  ReaderFactory reader_factory_ = nullptr;
  bool reuse_files_ = false;
  bool failed_ = false;
};

LocalSnapshots* ReaderOwner(::braft::SnapshotReader* reader);
::braft::SnapshotReader* WaitForCopy(::braft::SnapshotStorage& store, ::braft::SnapshotCopier* copier);

}  // namespace quorumkit::braft::legacy

#endif
