#include <braft/file_system_adaptor.h>
#include <braft/remote_file_copier.h>
#include <fcntl.h>
#include <gflags/gflags.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <limits>
#include <map>
#include <mutex>
#include <stop_token>
#include <thread>
#include <utility>

#include "../rpc_call.hpp"
#include "../snapshot_chunks.hpp"
#include "snapshot_throttle.hpp"

namespace braft {

DEFINE_int32(raft_max_byte_count_per_rpc, 128 * 1024, "Maximum number of bytes requested in a file RPC");
DEFINE_bool(raft_allow_read_partly_when_install_snapshot, true, "Allow a partial file reply when throttled");

namespace {

namespace compat = quorumkit::braft;
using Session = RemoteFileCopier::Session;
using Delay = std::chrono::milliseconds;

// The installed Session layout has no field for a C++ stop source. The
// session owns its channel use and file until its worker signals join.
struct Transfers {
  std::mutex mutex;
  std::map<const Session*, std::stop_source> stops;
};

Transfers& ActiveTransfers() {
  static auto* const transfers = new Transfers;
  return *transfers;
}

std::error_code Canceled() { return std::make_error_code(std::errc::operation_canceled); }

std::error_code WaitForRetry(Delay delay, std::stop_token stop) {
  std::condition_variable_any ready;
  std::mutex mutex;
  std::unique_lock lock(mutex);
  ready.wait_for(lock, stop, std::max(delay, Delay(1)), [] { return false; });
  return stop.stop_requested() ? Canceled() : std::error_code{};
}

bool ValidOptions(const CopyOptions& options) {
  return options.timeout_ms > 0 && options.timeout_ms <= std::numeric_limits<int>::max() && options.max_retry >= 0 &&
         options.retry_interval_ms >= 0 && options.retry_interval_ms <= std::numeric_limits<int>::max();
}

std::error_code WritePiece(FileAdaptor& file, compat::FilePiece piece) {
  butil::IOBuf data;
  if (data.append(piece.data.data(), piece.data.size()) != 0) {
    return std::make_error_code(std::errc::not_enough_memory);
  }

  if (!std::cmp_equal(file.write(data, static_cast<off_t>(piece.offset)), data.size())) {
    return std::make_error_code(std::errc::io_error);
  }

  return {};
}

std::error_code CopyFile(brpc::Channel& channel, const GetFileRequest& request, FileAdaptor* file,
                         const CopyOptions& options, const scoped_refptr<SnapshotThrottle>& throttle,
                         std::stop_token stop, butil::IOBuf& bytes) {
  if (FLAGS_raft_max_byte_count_per_rpc <= 0) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  const compat::SnapshotDownloadOptions download{.chunk_bytes = static_cast<size_t>(FLAGS_raft_max_byte_count_per_rpc),
                                                 .rate_limit = compat::legacy::MakeSnapshotRateLimit(throttle)};
  const auto delay = Delay(options.retry_interval_ms);
  const compat::StagedSnapshot::Fetch fetch = [&](const auto& packet, auto& reply) {
    for (int retries = 0;; ++retries) {
      auto ec = compat::detail::CallRpc(channel, compat::RpcMethod::kGetFile, packet, reply, stop,
                                        static_cast<int>(options.timeout_ms));
      if (!ec || ec == Canceled() || ec == std::errc::resource_unavailable_try_again || retries == options.max_retry) {
        return ec;
      }

      if ((ec = WaitForRetry(delay, stop))) {
        return ec;
      }
    }
  };
  const compat::StagedSnapshot::WaitForRetry retry = [&](auto) {
    const auto& rate = download.rate_limit;
    return WaitForRetry(rate && rate->retry_delay ? rate->retry_delay() : delay, stop);
  };

  const auto& source = request.filename();
  const auto limit = source == "__raft_snapshot_meta" ? compat::kMaxSnapshotManifestBytes
                     : file                           ? static_cast<uint64_t>(std::numeric_limits<off_t>::max())
                                                      : static_cast<uint64_t>(std::numeric_limits<int32_t>::max());
  const compat::detail::SnapshotChunks stream(request.reader_id(), download, fetch, retry,
                                              FLAGS_raft_allow_read_partly_when_install_snapshot);
  uint64_t end = 0;
  uint64_t size = 0;
  if (auto ec = stream.ReadFile(
          source, limit,
          [&](compat::FilePiece piece) {
            if (stop.stop_requested()) {
              return Canceled();
            }

            end = piece.offset + piece.data.size();
            if (file) {
              return WritePiece(*file, piece);
            }

            const bool wrote = bytes.resize(static_cast<size_t>(piece.offset)) == 0 &&
                               bytes.append(piece.data.data(), piece.data.size()) == 0;
            return wrote ? std::error_code{} : std::make_error_code(std::errc::not_enough_memory);
          },
          size)) {
    return ec;
  }

  if (stop.stop_requested()) {
    return Canceled();
  }

  if (!file) {
    return bytes.resize(static_cast<size_t>(size)) == 0 ? std::error_code{}
                                                        : std::make_error_code(std::errc::not_enough_memory);
  }

  // FileAdaptor has no truncate call. Extend a trailing hole with one
  // zero byte at its last offset. Empty files already have the right size.
  if (end < size) {
    if (auto ec = WritePiece(*file, {size - 1, std::string_view("\0", 1)})) {
      return ec;
    }
  }

  return file->sync() ? std::error_code{} : std::make_error_code(std::errc::io_error);
}

}  // namespace

RemoteFileCopier::RemoteFileCopier() : _reader_id(0) {}

int RemoteFileCopier::init(const std::string& uri, FileSystemAdaptor* fs, SnapshotThrottle* throttle) {
  if (_reader_id != 0 || FLAGS_raft_max_byte_count_per_rpc <= 0) {
    errno = EINVAL;
    return -1;
  }

  compat::RemoteSnapshotReader source;
  if (auto ec = compat::ParseSnapshotUri(uri, source)) {
    errno = ec.value();
    return -1;
  }

  brpc::ChannelOptions options;
  options.protocol = brpc::PROTOCOL_BAIDU_STD;
  options.max_retry = 0;
  if (_channel.Init(source.address.c_str(), &options) != 0) {
    errno = EINVAL;
    return -1;
  }

  _reader_id = source.reader_id;
  _fs = fs ? fs : default_file_system();
  _throttle = throttle;
  return 0;
}

int RemoteFileCopier::copy_to_file(const std::string& source, const std::string& dest, const CopyOptions* options) {
  auto session = start_to_copy_to_file(source, dest, options);
  if (!session) {
    return -1;
  }

  session->join();
  return session->status().error_code();
}

int RemoteFileCopier::copy_to_iobuf(const std::string& source, butil::IOBuf* dest, const CopyOptions* options) {
  auto session = start_to_copy_to_iobuf(source, dest, options);
  if (!session) {
    return -1;
  }

  session->join();
  return session->status().error_code();
}

scoped_refptr<Session> RemoteFileCopier::start_to_copy_to_file(const std::string& source, const std::string& dest,
                                                               const CopyOptions* options) {
  if (!_fs || source.empty() || dest.empty() || dest.find('\0') != std::string::npos ||
      (options && !ValidOptions(*options))) {
    errno = EINVAL;
    return {};
  }

  scoped_refptr<Session> session = new Session;
  auto error = butil::File::FILE_OK;
  session->_file = _fs->open(dest, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, nullptr, &error);
  if (!session->_file) {
    errno = error == butil::File::FILE_OK ? EIO : file_error_to_os_error(error);
    return {};
  }

  session->_channel = &_channel;
  session->_request.set_filename(source);
  session->_request.set_reader_id(_reader_id);
  session->_throttle = _throttle;
  if (options) {
    session->_options = *options;
  }

  session->send_next_rpc();
  return session;
}

scoped_refptr<Session> RemoteFileCopier::start_to_copy_to_iobuf(const std::string& source, butil::IOBuf* dest,
                                                                const CopyOptions* options) {
  if (!_fs || !dest || source.empty() || (options && !ValidOptions(*options))) {
    errno = EINVAL;
    return {};
  }

  scoped_refptr<Session> session = new Session;
  session->_channel = &_channel;
  session->_request.set_filename(source);
  session->_request.set_reader_id(_reader_id);
  session->_buf = dest;
  dest->clear();
  if (options) {
    session->_options = *options;
  }

  session->send_next_rpc();
  return session;
}

RemoteFileCopier::Session::Session()
    : _channel(nullptr),
      _file(nullptr),
      _retry_times(0),
      _finished(false),
      _rpc_call(),
      _buf(nullptr),
      _timer(),
      _throttle_token_acquire_time_us(0) {}

RemoteFileCopier::Session::~Session() {
  if (_file) {
    _file->close();
    delete _file;
  }
}

void RemoteFileCopier::Session::send_next_rpc() {
  auto& transfers = ActiveTransfers();
  std::stop_source stop;
  {
    std::scoped_lock lock(transfers.mutex);
    transfers.stops.emplace(this, stop);
  }

  try {
    std::thread([self = scoped_refptr<Session>(this), stop = stop.get_token()] {
      butil::IOBuf bytes;
      const auto error =
          CopyFile(*self->_channel, self->_request, self->_file, self->_options, self->_throttle, stop, bytes);
      std::scoped_lock lock(self->_mutex);
      if (self->_st.ok()) {
        if (error) {
          self->_st.set_error(error.value(), "%s", error.message().c_str());
        } else if (self->_buf) {
          self->_buf->swap(bytes);
        }
      }

      self->on_finished();
    }).detach();
  } catch (const std::system_error& error) {
    std::scoped_lock lock(_mutex);
    _st.set_error(error.code().value(), "%s", error.what());
    on_finished();
  }
}

// The stock header embeds a closure with this callback. The shim joins
// each RPC through CallRpc and never hands the embedded closure to brpc.
void RemoteFileCopier::Session::on_rpc_returned() { std::terminate(); }

void RemoteFileCopier::Session::cancel() {
  std::stop_source stop(std::nostopstate);
  {
    std::scoped_lock lock(_mutex);
    if (_finished || !_st.ok()) {
      return;
    }

    _st.set_error(ECANCELED, "File copy canceled");
    auto& transfers = ActiveTransfers();
    {
      std::scoped_lock active(transfers.mutex);
      if (const auto found = transfers.stops.find(this); found != transfers.stops.end()) {
        stop = found->second;
      }
    }

    if (!stop.stop_possible()) {
      on_finished();
      return;
    }
  }

  stop.request_stop();
}

void RemoteFileCopier::Session::join() { _finish_event.wait(); }

void RemoteFileCopier::Session::on_finished() {
  if (_file) {
    if (!_file->close() && _st.ok()) {
      _st.set_error(EIO, "Cannot close copied file");
    }

    delete std::exchange(_file, nullptr);
  }

  auto& transfers = ActiveTransfers();
  {
    std::scoped_lock lock(transfers.mutex);
    transfers.stops.erase(this);
  }

  _finished = true;
  _finish_event.signal();
}

}  // namespace braft
