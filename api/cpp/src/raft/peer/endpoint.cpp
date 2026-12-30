#include "endpoint.hpp"

#include <utility>

#include "profile.hpp"
#include "transport.hpp"

// The front desk has saved Steve. Can its reply finish a call that the
// leader made after a restart? Keep the driver's ticket here and give the
// transport a number for one call. Never reuse that number on restart.
// Accept a reply only from the peer we called.

namespace quorumkit::raft::peer {

Endpoint::Endpoint(ReplicaConfig config, DriverOptions options, const std::string& path, bool create, bool snapshots,
                   TimeMs now)
    : config_(std::move(config)), options_(options), store_(path, create, config_), snapshots_(snapshots) {
  Restart(now);
}

void Endpoint::Restart(TimeMs now) {
  driver_.reset();
  calls_.clear();
  updates_.clear();

  Startup startup;
  startup.find_snapshot = [&](std::optional<SnapshotMetadata>& snapshot) {
    const auto bytes = store_.Image();
    if (!bytes.empty()) {
      if (!snapshots_) {
        throw std::logic_error("Store needs a snapshot codec");
      }

      Reader image{bytes};
      snapshot = image.Snapshot();
      updates_.push_back({Update::Kind::kSnapshot, snapshot->position, image.Bytes(kSnapshotState)});
      image.End();
    }

    return std::error_code{};
  };
  startup.load_snapshot = [](const auto&) { return std::error_code{}; };

  auto apply = [this](uint64_t index, LogEntry entry) -> std::error_code {
    if (entry.kind == EntryKind::kData) {
      try {
        updates_.push_back({Update::Kind::kCommand, {entry.term, index}, std::move(entry.data)});
      } catch (...) {
        return std::make_error_code(std::errc::not_enough_memory);
      }
    }

    return {};
  };

  std::error_code error;
  driver_ = Driver::Open(config_, options_, store_.OpenLog(), startup, now, apply, error);
  CheckDriver(error);
}

std::error_code Endpoint::SaveSnapshot(TimeMs now, std::string_view data) {
  if (!snapshots_) {
    return std::make_error_code(std::errc::operation_not_supported);
  }

  // Both the C peer and Java reach this point. A larger state could
  // compact away the only log a new learner can use to catch up.
  if (data.size() > kSnapshotState) {
    return std::make_error_code(std::errc::message_size);
  }

  return driver_->SaveSnapshot(now, [&](const SnapshotMetadata& metadata) {
    Writer snapshot;
    snapshot.Snapshot(metadata);
    if (snapshot.data.size() > kImage - 4 - data.size()) {
      return SnapshotPublication{.error = std::make_error_code(std::errc::message_size)};
    }

    snapshot.Bytes(data);
    return SnapshotPublication{.error = store_.Publish(snapshot.data), .published = true};
  });
}

std::vector<Update> Endpoint::TakeUpdates() { return std::exchange(updates_, {}); }

std::vector<Call> Endpoint::TakeRequests() {
  std::vector<Call> outgoing;
  for (auto& request : driver_->TakeRequests()) {
    if (sequence_ == UINT64_MAX) {
      throw std::overflow_error("Raft call numbers exhausted");
    }

    outgoing.push_back({++sequence_, request.token.peer, Encode(request, store_), request.token.kind});
    calls_.emplace(sequence_, std::move(request.token));
  }

  return outgoing;
}

std::string Endpoint::Receive(TimeMs now, std::string_view sender, std::string_view packet) {
  if (packet.size() > kPacket) {
    throw InvalidPacket();
  }

  const protocol::Route route{config_.group_id, std::string(sender), config_.local_peer};
  return peer::Receive(*driver_, now, route, Reader{packet}, store_, updates_, snapshots_);
}

std::error_code Endpoint::Complete(TimeMs now, std::string_view sender, uint64_t id, std::string_view reply) {
  auto found = calls_.find(id);
  if (found == calls_.end()) {
    return {};
  }

  if (found->second.peer != sender) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  auto call = calls_.extract(found);
  const auto& token = call.mapped();
  std::optional<Reply> response;
  if (!reply.empty()) {
    try {
      response = DecodeReply(token.kind, Reader{reply});
    } catch (const InvalidPacket&) {
      // A malformed reply ends the call. Free the slot for a retry.
    }
  }

  return driver_->Complete(now, token, response ? &*response : nullptr);
}

}  // namespace quorumkit::raft::peer
