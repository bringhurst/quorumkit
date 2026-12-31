#pragma once

#include <system_error>

#include "quorumkit/raft/backup.h"
#include "quorumkit/raft/peer.hpp"

namespace quorumkit::raft {

// A saves 7. Pin the book and hand the job to a worker before A saves
// 9. The worker can finish the first copy even after the voter closes.
class Backup final {
 public:
  struct Options {
    std::filesystem::path spool;
    std::string instance;
    std::string job;
    std::string group;
    std::string snapshot_format;
    uint64_t minimum_index;
    uint64_t queue_bytes;
    uint64_t reserve_bytes;
  };

  // Reserve on the worker. A job has one owner at a time. Move it to
  // the voter thread only for Pin and back to the worker for Finish.
  explicit Backup(const Options& options) {
    const auto path = options.spool.string();
    const quorumkit_raft_export_options request{Peer::Name(path),
                                                Peer::Name(options.instance),
                                                Peer::Name(options.job),
                                                Peer::Name(options.group),
                                                Peer::Name(options.snapshot_format),
                                                options.minimum_index,
                                                options.queue_bytes,
                                                options.reserve_bytes};
    quorumkit_raft_export* job = nullptr;
    Check(quorumkit_raft_export_reserve(&request, &job));
    handle_.reset(job);
  }

  // Empty means no published image has reached the minimum. Discard the
  // job in that case. A position names the selected image, not a receipt.
  [[nodiscard]] std::optional<LogPosition> Pin(Peer& voter) {
    quorumkit_raft_log_position cut;
    const auto result = quorumkit_raft_peer_pin(voter.Handle(), handle_.get(), &cut);
    if (result == QUORUMKIT_RAFT_EXPORT_NOT_READY) return std::nullopt;
    if (result == QUORUMKIT_RAFT_EXPORT_STOPPED) {
      voter.handle_.reset();
      throw Peer::Stopped();
    }
    Check(result);
    return LogPosition{cut.term, cut.index};
  }

  // Success confirms the local image and its ready marker. The archive
  // worker still has to publish the protected parts at a destination.
  void Finish() { Check(quorumkit_raft_export_finish(handle_.get())); }

 private:
  static void Check(quorumkit_raft_export_result result) {
    switch (result) {
      case QUORUMKIT_RAFT_EXPORT_OK:
        return;
      case QUORUMKIT_RAFT_EXPORT_UNAVAILABLE:
        throw std::system_error(std::make_error_code(std::errc::operation_not_supported));
      case QUORUMKIT_RAFT_EXPORT_BUSY:
        throw std::system_error(std::make_error_code(std::errc::device_or_resource_busy));
      case QUORUMKIT_RAFT_EXPORT_FULL:
        throw std::system_error(std::make_error_code(std::errc::no_space_on_device));
      case QUORUMKIT_RAFT_EXPORT_EXISTS:
        throw std::system_error(std::make_error_code(std::errc::file_exists));
      case QUORUMKIT_RAFT_EXPORT_INVALID:
        throw std::invalid_argument("Check the Raft backup job, source and queue limits");
      default:
        throw std::system_error(std::make_error_code(std::errc::io_error));
    }
  }

  std::unique_ptr<quorumkit_raft_export, decltype(&quorumkit_raft_export_close)> handle_{nullptr,
                                                                                         quorumkit_raft_export_close};
};

}  // namespace quorumkit::raft
