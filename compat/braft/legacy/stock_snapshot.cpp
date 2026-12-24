#include "local_snapshot.hpp"

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
#include <braft/file_system_adaptor.h>
#include <braft/snapshot.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <map>
#include <utility>

#include "../snapshot_names.hpp"
#include "local_path.hpp"
#endif

namespace quorumkit::braft::legacy {

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
namespace {

// Stock objects keep their layout. The backing objects own the stage,
// directory pin and export.
template <typename Base, typename Backing>
class SnapshotHandles {
 public:
  void Add(const Base* key, std::unique_ptr<Backing> backing) {
    std::scoped_lock lock(mutex_);
    handles_.emplace(key, std::move(backing));
  }

  std::shared_ptr<Backing> Find(const Base* key) {
    std::scoped_lock lock(mutex_);
    const auto found = handles_.find(key);
    return found != handles_.end() ? found->second : nullptr;
  }

  void Remove(const Base* key) {
    // Destroying a copier can wait for its worker. Drop the handle
    // after unlocking so other copies can make progress.
    typename decltype(handles_)::node_type closing;
    {
      std::scoped_lock lock(mutex_);
      closing = handles_.extract(key);
    }
  }

 private:
  std::mutex mutex_;
  std::map<const Base*, std::shared_ptr<Backing>> handles_;
};

SnapshotHandles<::braft::SnapshotReader, Reader>& Readers() {
  static auto* const readers = new SnapshotHandles<::braft::SnapshotReader, Reader>;
  return *readers;
}

SnapshotHandles<::braft::SnapshotWriter, Writer>& Writers() {
  static auto* const writers = new SnapshotHandles<::braft::SnapshotWriter, Writer>;
  return *writers;
}

#ifdef QUORUMKIT_BRAFT_FILE_COPIER
struct CopyHandle {
  explicit CopyHandle(std::unique_ptr<::braft::SnapshotCopier> copier) : worker(std::move(copier)) {}

  std::unique_ptr<::braft::SnapshotCopier> worker;
  std::mutex mutex;
  bool joined = false;
};

SnapshotHandles<::braft::SnapshotCopier, CopyHandle>& Copies() {
  static auto* const copies = new SnapshotHandles<::braft::SnapshotCopier, CopyHandle>;
  return *copies;
}
#endif

// The installed braft headers define the layout of LocalSnapshotStorage.
// Keep the directory owner outside that object.
struct SnapshotStores {
  std::mutex mutex;
  std::map<const ::braft::LocalSnapshotStorage*, std::unique_ptr<LocalSnapshots>> stores;
};

SnapshotStores& Stores() {
  // A caller can destroy a static store after main has returned.
  static auto* const stores = new SnapshotStores;
  return *stores;
}

LocalSnapshots* Backing(const ::braft::LocalSnapshotStorage* key, const std::string& path) {
  auto& registry = Stores();
  std::scoped_lock lock(registry.mutex);
  if (const auto found = registry.stores.find(key); found != registry.stores.end()) {
    return found->second.get();
  }

  auto local = LocalPath(path, "");
  if (!local) {
    errno = EINVAL;
    return nullptr;
  }

  auto store = std::make_unique<LocalSnapshots>(std::move(*local));
  auto* result = store.get();
  registry.stores.emplace(key, std::move(store));
  return result;
}

void ReleaseBacking(const ::braft::LocalSnapshotStorage* key) {
  auto& registry = Stores();
  decltype(registry.stores)::node_type closing;
  {
    std::scoped_lock lock(registry.mutex);
    closing = registry.stores.extract(key);
  }
}

}  // namespace
#endif

LocalSnapshots* ReaderOwner(::braft::SnapshotReader* reader) {
  if (auto* local = dynamic_cast<Reader*>(reader)) {
    return local->Owner();
  }

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  if (const auto local = Readers().Find(reader)) {
    return local->Owner();
  }
#endif
  return nullptr;
}

}  // namespace quorumkit::braft::legacy

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
namespace braft {
namespace {

namespace legacy = quorumkit::braft::legacy;

constexpr char kSnapshotMetadata[] = "/__raft_snapshot_meta";

}  // namespace

LocalSnapshotWriter::LocalSnapshotWriter(const std::string& path, FileSystemAdaptor* fs) : _path(path), _fs(fs) {}

LocalSnapshotWriter::~LocalSnapshotWriter() { legacy::Writers().Remove(this); }

int LocalSnapshotWriter::init() { return legacy::Writers().Find(this) ? 0 : EINVAL; }

int64_t LocalSnapshotWriter::snapshot_index() {
  return _meta_table.has_meta() ? _meta_table.meta().last_included_index() : 0;
}

int LocalSnapshotWriter::save_meta(const SnapshotMeta& meta) {
  if (!meta.IsInitialized()) {
    return -1;
  }

  _meta_table.set_meta(meta);
  return 0;
}

int LocalSnapshotWriter::add_file(const std::string& name, const google::protobuf::Message* metadata) {
  static const LocalFileMeta empty;
  const auto* local = metadata ? dynamic_cast<const LocalFileMeta*>(metadata) : &empty;
  if (!local || (local->has_source() && local->source() != FILE_SOURCE_LOCAL) ||
      !quorumkit::braft::detail::ValidSnapshotPayloadName(name)) {
    return -1;
  }

  return _meta_table.add_file(name, *local);
}

int LocalSnapshotWriter::remove_file(const std::string& name) { return _meta_table.remove_file(name); }

void LocalSnapshotWriter::list_files(std::vector<std::string>* files) { _meta_table.list_files(files); }

int LocalSnapshotWriter::get_file_meta(const std::string& name, google::protobuf::Message* meta) {
  auto* local = dynamic_cast<LocalFileMeta*>(meta);
  return !meta || local ? _meta_table.get_file_meta(name, local) : -1;
}

int LocalSnapshotWriter::sync() {
  if (!ok()) {
    return -1;
  }

  const int result = _meta_table.save_to_file(_fs.get(), _path + kSnapshotMetadata);
  if (result != 0) {
    set_error(EIO, "Cannot sync snapshot metadata");
  }

  return result;
}

LocalSnapshotReader::LocalSnapshotReader(const std::string& path, butil::EndPoint addr, FileSystemAdaptor* fs,
                                         SnapshotThrottle* throttle)
    : _path(path), _addr(addr), _reader_id(0), _fs(fs), _snapshot_throttle(throttle) {}

LocalSnapshotReader::~LocalSnapshotReader() { legacy::Readers().Remove(this); }

int LocalSnapshotReader::init() { return legacy::Readers().Find(this) ? 0 : EINVAL; }

int64_t LocalSnapshotReader::snapshot_index() {
  const auto reader = legacy::Readers().Find(this);
  return reader ? reader->Manifest().index : 0;
}

int LocalSnapshotReader::load_meta(SnapshotMeta* meta) {
  const auto reader = legacy::Readers().Find(this);
  return reader && meta ? reader->load_meta(meta) : -1;
}

std::string LocalSnapshotReader::generate_uri_for_copy() {
  const auto reader = legacy::Readers().Find(this);
  return reader ? reader->generate_uri_for_copy() : std::string{};
}

void LocalSnapshotReader::list_files(std::vector<std::string>* files) {
  if (const auto reader = legacy::Readers().Find(this); reader && files) {
    reader->list_files(files);
    std::ranges::sort(*files);
  }
}

int LocalSnapshotReader::get_file_meta(const std::string& filename, google::protobuf::Message* meta) {
  const auto reader = legacy::Readers().Find(this);
  return reader ? reader->get_file_meta(filename, meta) : -1;
}

#ifdef QUORUMKIT_BRAFT_FILE_COPIER
LocalSnapshotCopier::LocalSnapshotCopier()
    : _tid{},
      _cancelled(false),
      _filter_before_copy_remote(false),
      _fs(nullptr),
      _throttle(nullptr),
      _writer(nullptr),
      _storage(nullptr),
      _reader(nullptr),
      _cur_session(nullptr) {}

#ifdef QUORUMKIT_BRAFT_COPY_MODE_CONSTRUCTOR
LocalSnapshotCopier::LocalSnapshotCopier(bool copy_file) : LocalSnapshotCopier() { _copy_file = copy_file; }
#endif

LocalSnapshotCopier::~LocalSnapshotCopier() { legacy::Copies().Remove(this); }

int LocalSnapshotCopier::init(const std::string& uri) {
  if (legacy::Copies().Find(this)) {
    return EALREADY;
  }

  return _copier.init(uri, _fs, _throttle);
}

void LocalSnapshotCopier::cancel() {
  if (const auto copy = legacy::Copies().Find(this)) {
    copy->worker->cancel();
  }
}

void LocalSnapshotCopier::join() {
  const auto copy = legacy::Copies().Find(this);
  if (!copy) {
    return;
  }

  std::scoped_lock lock(copy->mutex);
  if (copy->joined) {
    return;
  }

  copy->worker->join();
  if (copy->worker->ok()) {
    _reader = copy->worker->get_reader();
  } else {
    set_error(copy->worker->error_code(), "%s", copy->worker->error_cstr());
  }

  copy->joined = true;
}
#endif

const char* LocalSnapshotStorage::_s_temp_path = "temp";

LocalSnapshotStorage::LocalSnapshotStorage(const std::string& path)
    : _path(path), _filter_before_copy_remote(false), _last_snapshot_index(0) {}

LocalSnapshotStorage::~LocalSnapshotStorage() { legacy::ReleaseBacking(this); }

int LocalSnapshotStorage::init() {
  auto* store = legacy::Backing(this, _path);
  if (!store) {
    return EINVAL;
  }

  return store->Init([](std::unique_ptr<legacy::Reader> reader) -> SnapshotReader* {
    std::unique_ptr<SnapshotReader> stock(new LocalSnapshotReader(reader->get_path(), {}, nullptr, nullptr));
    legacy::Readers().Add(stock.get(), std::move(reader));
    return stock.release();
  });
}

SnapshotWriter* LocalSnapshotStorage::create() {
  auto* store = legacy::Backing(this, _path);
  auto writer = store ? store->CreateWriter() : nullptr;
  if (!writer) {
    return nullptr;
  }

  std::unique_ptr<SnapshotWriter> stock(new LocalSnapshotWriter(writer->get_path(), default_file_system()));
  legacy::Writers().Add(stock.get(), std::move(writer));
  return stock.release();
}

int LocalSnapshotStorage::close(SnapshotWriter* writer) {
  auto* store = legacy::Backing(this, _path);
  const auto local = legacy::Writers().Find(writer);
  if (!store || !local || local->Owner() != store) {
    return EINVAL;
  }

  const std::unique_ptr<SnapshotWriter> closing(writer);
  if (!closing->ok()) {
    return closing->error_code();
  }

  auto& table = static_cast<LocalSnapshotWriter&>(*closing)._meta_table;
  if (!table.has_meta() || local->save_meta(table.meta()) != 0) {
    return EINVAL;
  }

  std::vector<std::string> files;
  table.list_files(&files);
  for (const auto& name : files) {
    LocalFileMeta meta;
    if (table.get_file_meta(name, &meta) != 0 || local->add_file(name, &meta) != 0) {
      return EINVAL;
    }
  }

  // Seal checks every payload and writes a fresh manifest. Drop any
  // metadata written by sync() before running that check.
  if (unlink((closing->get_path() + kSnapshotMetadata).c_str()) != 0 && errno != ENOENT) {
    return errno;
  }

  return store->CloseWriter(*local);
}

SnapshotReader* LocalSnapshotStorage::open() {
  auto* store = legacy::Backing(this, _path);
  return store ? store->OpenAt(_addr) : nullptr;
}

int LocalSnapshotStorage::close(SnapshotReader* reader) {
  auto* store = legacy::Backing(this, _path);
  return store ? store->close(reader) : EINVAL;
}

SnapshotReader* LocalSnapshotStorage::copy_from(const std::string& uri) {
  return legacy::WaitForCopy(*this, start_to_copy_from(uri));
}

SnapshotCopier* LocalSnapshotStorage::start_to_copy_from(const std::string& uri) {
  const bool copy_payload = []<class Store>(const Store& self) {
    if constexpr (requires { self._copy_file; }) {
      return self._copy_file;
    }

    return true;
  }(*this);
  if (!copy_payload) {
    errno = EOPNOTSUPP;
    return nullptr;
  }

  auto* store = legacy::Backing(this, _path);
  if (!store) {
    return nullptr;
  }

#ifdef QUORUMKIT_BRAFT_FILE_COPIER
  auto copier = std::make_unique<LocalSnapshotCopier>();
  copier->_storage = this;
  std::unique_ptr<SnapshotCopier> worker(store->StartCopy(uri, _addr));
  if (!worker) {
    return nullptr;
  }

  legacy::Copies().Add(copier.get(), std::make_unique<legacy::CopyHandle>(std::move(worker)));
  return copier.release();
#else
  return store->StartCopy(uri, _addr);
#endif
}

int LocalSnapshotStorage::close(SnapshotCopier* copier) {
#ifdef QUORUMKIT_BRAFT_FILE_COPIER
  auto* local = dynamic_cast<LocalSnapshotCopier*>(copier);
  if (!local || local->_storage != this) {
    return EINVAL;
  }

  delete local;
  return 0;
#else
  auto* store = legacy::Backing(this, _path);
  return store ? store->close(copier) : EINVAL;
#endif
}

int LocalSnapshotStorage::set_filter_before_copy_remote() {
  auto* store = legacy::Backing(this, _path);
  return store ? store->set_filter_before_copy_remote() : EINVAL;
}

int LocalSnapshotStorage::set_file_system_adaptor(FileSystemAdaptor* fs) {
  auto* store = legacy::Backing(this, _path);
  return store ? store->set_file_system_adaptor(fs) : EINVAL;
}

int LocalSnapshotStorage::set_snapshot_throttle(SnapshotThrottle* throttle) {
  auto* store = legacy::Backing(this, _path);
  return store ? store->set_snapshot_throttle(throttle) : EINVAL;
}

SnapshotStorage* LocalSnapshotStorage::new_instance(const std::string& path) const {
  const auto local = legacy::LocalPath(path, "");
  return local ? legacy::CreateLocalSnapshotStorage(*local) : nullptr;
}

butil::Status LocalSnapshotStorage::gc_instance(const std::string& path) const {
  const auto local = legacy::LocalPath(path, "");
  return local ? legacy::DestroyLocalSnapshotStorage(*local) : butil::Status{EINVAL, "Invalid snapshot path"};
}

}  // namespace braft
#endif
