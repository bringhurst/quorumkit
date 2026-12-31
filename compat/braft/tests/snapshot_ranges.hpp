// D lost the second range of the commands file. Which bytes will it ask
// for next? Read from the real source and keep the lost reply for comparison.
#pragma once

#include <memory>
#include <string>

#include "../snapshot_cursor.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "quorumkit/braft/snapshot_rpc.hpp"

namespace simulation {

class Ranges {
  using Cursor = quorumkit::braft::detail::SnapshotCursor;
  using Packet = quorumkit::braft::RpcPacket;

 public:
  using Reader = std::shared_ptr<const quorumkit::braft::SnapshotFiles>;

  Ranges(const quorumkit::braft::SnapshotDownloadTask& task, Reader reader)
      : cursor_(task.storage, &task.expected, task.reader.reader_id, {.chunk_bytes = 8}), reader_(std::move(reader)) {}

  std::string Event() const {
    using Phase = Cursor::Phase;
    switch (cursor_.Next()) {
      case Phase::kManifest:
        return "fetch manifest";
      case Phase::kOpen:
        return "open commands";
      case Phase::kRange:
        return (missing_ ? "retry offset " : "fetch offset ") + std::to_string(cursor_.Offset());
      case Phase::kClose:
        return "close commands at " + std::to_string(cursor_.Offset());
      case Phase::kSeal:
        return "seal download";
      default:
        throw std::logic_error("download already finished");
    }
  }

  std::error_code Step() {
    return cursor_.Step([this](const Packet& call, Packet& reply) {
      if (auto error = reader_->GetFile(call, reply)) {
        return error;
      }

      if (missing_) {
        if (cursor_.Offset() != 8 || call.body != request_ || reply.body != lost_.body ||
            reply.attachment != lost_.attachment) {
          throw std::runtime_error("retry changed the request or the snapshot bytes");
        }
        missing_ = false;
        retried_ = true;
      } else if (!retried_ && cursor_.Offset() == 8) {
        request_ = call.body;
        lost_ = std::move(reply);
        missing_ = true;
        return std::make_error_code(std::errc::resource_unavailable_try_again);
      }
      return std::error_code{};
    });
  }

  bool Missing() const { return missing_; }

  std::shared_ptr<quorumkit::braft::StagedSnapshot> Take() {
    auto stage = cursor_.Take();
    if (stage && (!retried_ || missing_)) {
      throw std::runtime_error("sealed a download without the missing range");
    }
    return stage;
  }

 private:
  Cursor cursor_;
  Reader reader_;
  std::string request_;
  Packet lost_;
  bool missing_ = false;
  bool retried_ = false;
};

}  // namespace simulation
