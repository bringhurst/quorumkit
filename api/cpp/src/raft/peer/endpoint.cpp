#include "endpoint.hpp"

#include <utility>

#include "../../instance.hpp"
#include "driver_access.hpp"
#include "image.hpp"
#include "profile.hpp"
#include "transport.hpp"

// The front desk has saved Steve. Can its reply finish a call that the
// leader made after a restart? Keep the driver's ticket here and give the
// transport a number for one call. Never reuse that number on restart.
// Accept a reply only from the peer we called.

namespace quorumkit::raft::peer {

Endpoint::Endpoint(ReplicaConfig config, DriverOptions options, const std::string& path, bool create,
                   std::string format, TimeMs now)
    : config_(std::move(config)), options_(options), store_(Store::Open(path, create, config_, std::move(format))) {
  // Two full images with their headers exceed the transport's 128 MiB
  // send budget. Reserve one offer before reading or encoding any image.
  options_.max_snapshot_flights = 1;
  Restart(now);
}

Driver& Endpoint::driver() {
  if (!driver_ || candidate_) {
    throw std::logic_error("Finish preparing the Raft image before another event");
  }
  return *driver_;
}

void Endpoint::Restart(TimeMs now) {
  candidate_.reset();
  driver_.reset();
  calls_.clear();
  updates_.clear();
  transfers_.reset();
  transfer_wait_.reset();
  saves_ = {};
  installs_ = {};
  offers_ = {};
  // A worker can still own the previous permit. It cannot publish
  // through the new session, even at exactly the same applied index.
  capture_owner_ = 0;
  wanted_ = 0;
  retry_ = {};
  grace_ = {};
  job_.reset();
  capture_.reset();

  // Check the file before opening the log. Even ordinary log recovery
  // can repair a torn tail or remove an obsolete segment.
  if (auto image = store_->Pin()) {
    candidate_.emplace(Candidate{NewInstance(), std::nullopt, std::move(image->view.snapshot), std::move(image->record),
                                 image->view.state});
    return;
  }

  Open(now, std::nullopt);
}

std::string Endpoint::Prepared(TimeMs now, uint64_t ticket) {
  // Consume exactly one ticket before touching the log. A restart can
  // load this same cut, so the position cannot identify a completion.
  if (!candidate_ || candidate_->ticket != ticket) {
    throw InvalidPacket();
  }
  auto candidate = std::move(*candidate_);
  candidate_.reset();
  if (candidate.download) {
    // Only the live candidate ticket can attest to a completed decoder.
    installs_.Validated();
    return Install(driver(), now, *store_, candidate, updates_, installs_);
  }

  // RESTORE activates the private state. No second decode can fail after repair.
  updates_.push_back({Update::Kind::kSnapshot, candidate.snapshot.position, {}});
  Open(now, std::move(candidate.snapshot));
  return {};
}

void Endpoint::Open(TimeMs now, std::optional<SnapshotMetadata> saved) {
  Startup startup;
  startup.find_snapshot = [&](std::optional<SnapshotMetadata>& snapshot) {
    snapshot = std::move(saved);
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

  const auto cut = saved ? saved->position : LogPosition{};
  auto log = store_->OpenLog(cut);
  if (log->FirstIndex() <= cut.index) {
    // This host has decoded the image. Driver::Open calls prepare after
    // checking the hard state, terms and voter lists. A conflicting or
    // short log has already moved its base by then. A matching log may
    // still contain the entire prefix from before publication.
    startup.prepare = [storage = log.get(), cut] {
      if (storage->FirstIndex() > cut.index) {
        return std::error_code{};
      }
      return storage->CompactPrefix(cut.index + 1);
    };
  }

  std::error_code error;
  driver_ = Driver::Open(config_, options_, std::move(log), startup, now, apply, error);
  CheckDriver(error);
}

void Endpoint::PaceTransfers(ByteRate rate) {
  if (Format().empty()) throw std::invalid_argument("Open the voter with a snapshot reader");
  if (transfers_) throw std::invalid_argument("Snapshot transfer rate already set");
  if (rate.burst_bytes < kInstallHeader + kImage) {
    throw std::invalid_argument("Use a burst large enough for any native snapshot");
  }

  // The driver belongs to this endpoint and dies before its store or
  // bucket. Charge at offer time, including when a reply later gets lost.
  auto& owner = driver();
  ByteBucket bucket(rate);
  detail::DriverAccess::SnapshotCredit(owner, [this](std::string_view peer, TimeMs now) {
    const auto bytes = InstallBytes(config_, peer, store_->ImageBytes().value());
    transfer_wait_ = transfers_->Spend(now, bytes);
    if (transfer_wait_) offers_.Paced();
    return !transfer_wait_;
  });
  transfers_ = bucket;
}

std::error_code Endpoint::SaveSnapshot(TimeMs now, std::string_view data) {
  // A manual save uses the same writer as an admitted capture.
  if (!capture_.expired()) return std::make_error_code(std::errc::operation_in_progress);
  return WriteSnapshot(now, data, SnapshotPlan::Action::kManual);
}

std::error_code Endpoint::WriteSnapshot(TimeMs now, std::string_view data, SnapshotPlan::Action trigger) {
  // An offer queued during encoding still needs the current image.
  // TakeRequests copies the bytes. After that the reply can wait.
  if (detail::DriverAccess::QueuedSnapshot(driver())) {
    return std::make_error_code(std::errc::operation_in_progress);
  }

  SaveAttempt attempt(saves_, now, data.size(), trigger);
  if (store_->Format().empty()) {
    attempt.Result(SaveResult::kNoReader);
    return std::make_error_code(std::errc::operation_not_supported);
  }

  // Both the C peer and Java reach this point. A larger state could
  // compact away the only log a new learner can use to catch up.
  if (data.size() > kSnapshotState) {
    attempt.Result(SaveResult::kTooLarge);
    return std::make_error_code(std::errc::message_size);
  }

  SnapshotPublication publication;
  const auto result = driver().SaveSnapshot(now, [&](const SnapshotMetadata& metadata) {
    attempt.Encoding(metadata.position);
    const auto image = WriteImage(config_.group_id, store_->Format(), metadata, data);
    attempt.Publishing(image.size());
    publication = store_->Publish(image);
    attempt.Published(publication);
    return publication;
  });

  // Let the driver record the publication state first. An admitted
  // writer can retry ENOSPC only if the stage never reached rename.
  if (publication.error) throw ImageWriteError(publication);

  // A successful publication can still be followed by a failed prefix
  // edit. Only the complete driver event earns a successful result.
  if (!result) {
    attempt.Result(SaveResult::kSaved);
  } else if (!publication.published && result == std::errc::invalid_argument) {
    attempt.Result(SaveResult::kRefused);
  }
  return result;
}

std::optional<Generation> Endpoint::PinSnapshot(uint64_t minimum_index) {
  if (!updates_.empty()) {
    throw std::logic_error("Finish applying Raft updates before export");
  }

  SnapshotMetadata expected;
  CheckDriver(detail::DriverAccess::Published(driver(), expected));
  if (expected.position.index == 0 || expected.position.index < minimum_index) {
    return std::nullopt;
  }

  // A missing current image is a disk failure. Never substitute another
  // generation even if its checksum, group and application format match.
  auto image = store_->Pin();
  if (!image || !Matches(image->view.snapshot, expected)) {
    throw InvalidPacket();
  }
  return image;
}

std::vector<Update> Endpoint::TakeUpdates() { return std::exchange(updates_, {}); }

std::vector<Call> Endpoint::TakeRequests() {
  std::vector<Call> outgoing;
  for (auto& request : driver().TakeRequests()) {
    if (sequence_ == UINT64_MAX) {
      throw std::overflow_error("Raft call numbers exhausted");
    }

    outgoing.push_back({++sequence_, request.token.peer, Encode(request, *store_), request.token.kind});
    const auto& token = calls_.emplace(sequence_, std::move(request.token)).first->second;
    if (token.kind == RequestKind::kSnapshot) {
      const auto cut = std::get<protocol::SnapshotRequest>(request.request).snapshot.position;
      const bool retry = detail::DriverAccess::NoteSnapshotOffer(driver(), token);
      offers_.Encoded(cut, outgoing.back().packet.size(), retry);
    }
  }

  return outgoing;
}

std::string Endpoint::Receive(TimeMs now, std::string_view sender, std::string_view packet) {
  if (packet.size() > kPacket) {
    throw InvalidPacket();
  }

  const protocol::Route route{config_.group_id, std::string(sender), config_.local_peer};
  return peer::Receive(driver(), now, route, Reader{packet}, *store_, candidate_, installs_);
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

  // The host returned a matching ticket exactly once. Record the
  // transport outcome before Raft checks the term and learner deadline.
  if (token.kind == RequestKind::kSnapshot) offers_.Completed(response.has_value());
  return driver().Complete(now, token, response ? &*response : nullptr);
}

}  // namespace quorumkit::raft::peer
