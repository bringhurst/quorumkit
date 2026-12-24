#include <map>

#include "transport.hpp"

namespace quorumkit::raft::java {
namespace {

// Keep these numbers in sync with NativeDriver. All calls run on the thread
// that opened the handle. No Java callback runs inside a driver event.
enum class Op : int {
  Open,
  Tick,
  Submit,
  Read,
  CheckRead,
  CancelRead,
  Receive,
  Complete,
  Snapshot,
  Voters,
  Transfer,
  Restart
};

class Bridge {
 public:
  Writer output;

  void Run(Op op, TimeMs now, Reader input) {
    Writer reply;
    uint64_t index = 0;
    std::error_code error;

    if (op != Op::Open && !driver_) {
      throw std::logic_error("Driver closed");
    }

    try {
      switch (op) {
        case Op::Open:
          Configure(input);
          Start(now);
          break;
        case Op::Restart:
          Start(now);
          break;
        case Op::Tick:
          error = driver_->Tick(now);
          break;
        case Op::Submit: {
          const auto term = input.Number();
          LogPosition position{};
          error = driver_->Submit(now, term, input.data, position);
          index = position.index;
          break;
        }
        case Op::Read: {
          ReadQuorum read;
          error = driver_->BeginReadQuorum(now, input.Number(), read);
          if (!error) {
            index = ++sequence_;
            reads_.emplace(index, std::move(read));
          }
          break;
        }
        case Op::CheckRead:
        case Op::CancelRead: {
          const auto id = input.Number();
          if (op == Op::CheckRead) {
            error = driver_->CheckReadQuorum(reads_.at(id));
          }
          if (error != std::errc::resource_unavailable_try_again) {
            reads_.erase(id);
          }
          break;
        }
        case Op::Receive: {
          const protocol::Route route{config_.group_id, input.Bytes(), config_.local_peer};
          reply.data = Receive(*driver_, now, route, input, *db_, applied_, snapshots_);
          break;
        }
        case Op::Complete: {
          auto request = calls_.extract(input.Number());
          if (!request.empty()) {
            const auto& token = request.mapped();
            std::optional<Reply> response;
            if (!input.data.empty()) {
              try {
                response = DecodeReply(token.kind, input);
              } catch (const InvalidPacket&) {
                // Finish malformed replies as lost calls to free the flight.
              }
            }

            error = driver_->Complete(now, token, response ? &*response : nullptr);
          }
          break;
        }
        case Op::Snapshot:
          error = driver_->SaveSnapshot(now, [&](const SnapshotMetadata& metadata) {
            Writer snapshot;
            snapshot.Snapshot(metadata);
            snapshot.Bytes(input.data);
            return SnapshotPublication{.error = db_->Publish(snapshot.data), .published = true};
          });
          break;
        case Op::Voters: {
          const auto term = input.Number();
          error = driver_->ChangeVoters(now, term, input.Peers());
          break;
        }
        case Op::Transfer: {
          const auto term = input.Number();
          error = driver_->TransferLeadership(now, term, input.Bytes());
          break;
        }
        default:
          throw InvalidPacket();
      }
    } catch (const InvalidPacket&) {
      if (op != Op::Receive) {
        throw;
      }

      error = std::make_error_code(std::errc::invalid_argument);
    } catch (const std::system_error& e) {
      if (!driver_) {
        throw;
      }

      error = e.code();
    }

    ReplicaView view;
    CheckDriver(driver_->GetView(view));

    output = {};
    output.Byte(!error ? 0 : error == std::errc::resource_unavailable_try_again ? 1 : 2);
    output.Bytes(error ? error.message() : "");
    output.Long(index);
    output.Bytes(reply.data);
    WriteView(view);

    output.data += applied_.data;
    output.Byte(0);
    applied_ = {};

    auto requests = driver_->TakeRequests();
    output.Count(requests.size());
    for (auto& request : requests) {
      output.Long(++sequence_);
      output.Bytes(request.token.peer);
      output.Bytes(Encode(request, *db_));
      calls_.emplace(sequence_, std::move(request.token));
    }
  }

 private:
  void Configure(Reader input) {
    config_.group_id = input.Bytes();
    config_.local_peer = input.Bytes();
    config_.initial_voters.peers = input.Peers();
    const auto path = input.Bytes();
    const bool create = input.Byte();
    snapshots_ = input.Byte();
    options_.seed = input.Number();
    options_.election_timeout_ms = input.Number(4);
    options_.election_jitter_ms = input.Number(4);
    options_.heartbeat_ms = input.Number(4);
    input.End();

    db_ = std::make_unique<Store>(path, create, config_);
  }

  void Start(TimeMs now) {
    calls_.clear();
    reads_.clear();
    driver_.reset();

    Startup startup;
    startup.find_snapshot = [&](std::optional<SnapshotMetadata>& snapshot) {
      const auto bytes = db_->Image();
      if (!bytes.empty()) {
        if (!snapshots_) {
          throw std::logic_error("Store needs a snapshot codec");
        }

        Reader image{bytes};
        snapshot = image.Snapshot();
        applied_.Byte(2);
        applied_.Position(snapshot->position);
        applied_.Bytes(image.Bytes());
        image.End();
      }

      return std::error_code{};
    };
    startup.load_snapshot = [](const auto&) { return std::error_code{}; };

    auto apply = [&](uint64_t index, LogEntry entry) {
      if (entry.kind == EntryKind::kData) {
        applied_.Byte(1);
        applied_.Position({entry.term, index});
        applied_.Bytes(entry.data);
      }

      return std::error_code{};
    };

    std::error_code error;
    driver_ = Driver::Open(config_, options_, db_->OpenLog(), startup, now, apply, error);
    CheckDriver(error);
  }

  void WriteView(const ReplicaView& view) {
    output.Byte(static_cast<uint8_t>(view.role));
    output.Long(view.term);
    output.Bytes(view.known_leader.value_or(""));
    output.Long(view.last_log.index);
    output.Long(view.committed);
    output.Long(view.applied);
    output.Long(view.snapshot.index);
    output.Long(view.configuration_index);
    output.Byte(view.leader_ready);
    output.Byte(view.changing_voters);
    output.Byte(view.transferring);
    output.Peers(view.voters.peers);
    output.Peers(view.voters.old_peers);
    output.Long(driver_->NextDeadline().value());
  }

  ReplicaConfig config_;
  DriverOptions options_;
  bool snapshots_ = false;
  std::unique_ptr<Store> db_;
  std::unique_ptr<Driver> driver_;
  Writer applied_;
  uint64_t sequence_ = 0;
  std::map<uint64_t, RequestToken> calls_;
  std::map<uint64_t, ReadQuorum> reads_;
};

}  // namespace
}  // namespace quorumkit::raft::java

using quorumkit::raft::java::Bridge;

extern "C" {

[[gnu::visibility("default")]] Bridge* qk_java_create() noexcept {
  try {
    return new Bridge();
  } catch (...) {
    return nullptr;
  }
}

[[gnu::visibility("default")]] void qk_java_close(Bridge* bridge) noexcept { delete bridge; }

// Output belongs to the handle until the next call. A negative length
// reports a fatal error. Java closes the handle before accepting more work.
[[gnu::visibility("default")]] int64_t qk_java_call(Bridge* bridge, int op, uint64_t now, const char* data,
                                                    int64_t size, const char** output) noexcept {
  try {
    bridge->Run(static_cast<quorumkit::raft::java::Op>(op), now,
                quorumkit::raft::java::Reader{std::string_view(data, size)});
    *output = bridge->output.data.data();
    return static_cast<int64_t>(bridge->output.data.size());
  } catch (const std::exception& e) {
    try {
      bridge->output.data = e.what();
      *output = bridge->output.data.data();
      return -static_cast<int64_t>(bridge->output.data.size());
    } catch (...) {
      return 0;
    }
  } catch (...) {
    return 0;
  }
}
}
