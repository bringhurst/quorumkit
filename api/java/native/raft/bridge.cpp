#include <map>
#include <new>
#include <utility>
#include <variant>

#include "capture.hpp"
#include "endpoint.hpp"
#include "frame.hpp"
#include "handle.hpp"
#include "quorumkit/raft.h"

#ifdef QUORUMKIT_RAFT_BACKUP
#include "backup.hpp"
#endif

namespace quorumkit::raft::java {
namespace {

using peer::CheckDriver;
using peer::InvalidPacket;
using peer::Reader;
using peer::Writer;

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
  Restart,
  ReadMembership,
  CheckApplied,
  Prepared,
  PlanSnapshot,
  PublishCapture,
  RequestCapture,
  PaceSnapshotTransfers
};

class Bridge final : public quorumkit::java::Handle {
 public:
#ifdef QUORUMKIT_RAFT_BACKUP
  int32_t Pin(Export& job, uint64_t* cut) {
    if (!endpoint_) return 2;
    return job.Pin(*endpoint_, cut);
  }
#endif

  int32_t Reserve(const quorumkit_raft_capture_pool& pool, TimeMs now, Reader input, uint64_t* out) {
    if (!endpoint_) return QUORUMKIT_RAFT_PEER_INVALID;
    return capture_.Reserve(*endpoint_, pool, now, input, out);
  }

  void ReleaseCapture() noexcept { capture_.Release(); }

  void Share(const peer::OfferPool& pool, bool incoming) {
    if (incoming) {
      // Check the pool before creating a store. The receiver must have
      // its allowance before the listener can admit the first packet.
      if (endpoint_ || receiver_) throw std::invalid_argument("Set one receiver pool before open");
      receiver_.emplace(pool, peer::OfferPool::Direction::kReceive);
      return;
    }

    if (!endpoint_) throw std::invalid_argument("Open the Raft voter first");
    endpoint_->ShareTransfers(pool);
  }

  void StopOwner() noexcept {
    // Simulations keep the disk across restarts. A lost reply cannot
    // return a ticket after the owner stops. Drop its reference now.
    output = {};
    offer_.reset();
    capture_.Release();
    reads_.clear();
    if (endpoint_) endpoint_->Stop();
  }

  detail::OfferCredit* Hold(uint64_t id) noexcept {
    if (!offer_ || id != offer_id_) return nullptr;
    return new (std::nothrow) detail::OfferCredit(std::move(offer_));
  }

  const std::string& Call(int op, uint64_t now, std::string_view request) override {
    Run(static_cast<Op>(op), now, Reader{request});
    return output.data;
  }

 private:
  using Read = std::variant<ReadQuorum, MembershipRead>;
  Writer output;

  static uint8_t Code(Op op, std::error_code error, const ReplicaView& view) {
    if (!error) {
      return 0;
    }
    if (error == std::errc::resource_unavailable_try_again) {
      return 1;
    }

    // Match the C peer. A ready leader can reject the approved list even
    // when the caller still holds leadership in the right term.
    if (op == Op::Voters && error == std::errc::operation_not_permitted && view.leader_ready) {
      return 3;
    }

    return 2;
  }

  // Only the snapshot call carries this prefix. Keep it with the error
  // when a failed publication leaves the driver unable to return a view.
  void WriteSave(bool stopped) {
    const auto batch = endpoint_->Saves().Take();
    if (batch.count != 1 || batch.dropped) throw std::logic_error("Missing Raft snapshot outcome");

    const auto& save = batch.records.front();
    output.Byte(stopped);
    output.Byte(static_cast<uint8_t>(save.result));
    output.Byte(static_cast<uint8_t>(save.trigger));
    output.Position(save.cut);
    output.Long(save.owner_ms);
    output.Long(save.state_bytes);
    output.Long(save.image_bytes);
    output.Long(save.elapsed_ns);
    output.Long(save.encode_ns);
    output.Long(save.publish_ns);
  }

  // Prefix only turns that handle an offer or its validation ticket.
  // The application counts activation after this downcall returns.
  void WriteInstalls() {
    const auto& seen = endpoint_->Installs();
    output.Byte(5);
    output.Long(seen.offers);
    output.Long(seen.image_bytes);
    output.Long(seen.refused);
    output.Long(seen.covered);
    output.Long(seen.validated);
    output.Long(seen.published);
    output.Long(seen.ready);
    output.Position(seen.latest);
    output.Byte(static_cast<uint8_t>(seen.outcome));
    output.Byte(static_cast<uint8_t>(seen.publication));
    output.Byte(static_cast<uint8_t>(seen.edits.suffix));
    output.Byte(static_cast<uint8_t>(seen.edits.through));
    output.Position(seen.edits.cut);
    output.Long(seen.edits.first_index);
  }

  // Only positive thresholds reach the bridge. Zero means omitted.
  // This query must leave the event clock, application and outbox alone.
  void Plan(TimeMs now, Reader input) {
    const auto limits = ReadPolicy(input);
    const auto request = static_cast<SnapshotCheck>(input.Byte());
    input.End();

    SnapshotPlan plan;
    CheckDriver(endpoint_->driver().PlanSnapshot(now, limits, request, plan));
    const auto& usage = plan.usage;
    const auto changes = usage.changes.value_or(LogUsage::Changes{});
    output.Byte(static_cast<uint8_t>(plan.action));
    output.Long(plan.deadline_ms.value_or(0));
    output.Position(usage.snapshot);
    output.Long(usage.applied);
    output.Position(usage.tip);
    output.Byte(usage.since_snapshot.bytes.has_value());
    output.Long(usage.since_snapshot.bytes.value_or(0));
    output.Long(usage.waiting.bytes.value_or(0));
    output.Long(changes.latest_index);
    output.Byte(changes.oldest_ms.has_value());
    output.Long(changes.oldest_ms.value_or(0));
  }

  // Only a new packet, a completed ticket or a pacing decision can
  // change this view. Keep it off the other event frames.
  void WriteTransfers(const peer::Transfers& before) {
    const auto& sent = endpoint_->Offers();
    if (before.encoded == sent.encoded && before.outstanding == sent.outstanding && before.paced == sent.paced &&
        before.saturated == sent.saturated) {
      return;
    }
    output.Byte(8);
    output.Long(sent.encoded);
    output.Long(sent.bytes);
    output.Long(sent.peak);
    output.Long(sent.retries);
    output.Long(sent.retry_bytes);
    output.Long(sent.outstanding);
    output.Long(sent.replies);
    output.Long(sent.no_reply);
    output.Long(sent.paced);
    output.Byte(sent.saturated);
    output.Position(sent.latest);
  }

  void Run(Op op, TimeMs now, Reader input) {
    output = {};
    offer_.reset();
    const auto before = endpoint_ ? endpoint_->Offers() : peer::Transfers{};
    uint64_t index = 0;
    std::string reply;
    std::error_code error;

    if (op == Op::Open) {
      Open(now, input);
    } else if (!endpoint_) {
      throw std::logic_error("Driver closed");
    } else if (op == Op::PaceSnapshotTransfers) {
      const peer::ByteRate rate{input.Number(), input.Number()};
      input.End();
      try {
        endpoint_->PaceTransfers(rate);
        output.Byte(1);
      } catch (const std::invalid_argument&) {
        output.Byte(0);
      }
      return;
    } else if (op == Op::PlanSnapshot) {
      Plan(now, input);
      return;
    } else if (op == Op::RequestCapture) {
      const auto minimum = input.Number();
      input.End();
      peer::CaptureInterest order;
      CheckDriver(endpoint_->RequestCapture(now, minimum, order));
      output.Byte(static_cast<uint8_t>(order.place));
      output.Position(order.base);
      output.Long(order.target);
      output.Long(order.wanted);
      return;
    } else if (op == Op::Prepared) {
      const auto ticket = input.Number();
      input.End();
      const auto* pending = endpoint_->Pending();
      const bool install = pending && pending->ticket == ticket && pending->download;
      try {
        reply = endpoint_->Prepared(now, ticket);
      } catch (const std::exception& failure) {
        // Preserve the last completed edit even if the driver stopped.
        if (!install) throw;
        WriteInstalls();
        output.Byte(6);
        output.Bytes(failure.what());
        return;
      }
      if (install) WriteInstalls();
    } else if (op == Op::Restart) {
      reads_.clear();
      capture_.Release();
      endpoint_->Restart(now);
    } else if (op == Op::Snapshot || op == Op::PublishCapture) {
      try {
        error = op == Op::Snapshot ? endpoint_->SaveSnapshot(now, input.data)
                                   : capture_.Publish(*endpoint_, now, input.data);
      } catch (const std::exception& failure) {
        WriteSave(true);
        output.Bytes(failure.what());
        return;
      }
    } else {
      const auto offers = endpoint_->Installs().offers;
      try {
        error = Event(op, now, input, index, reply);
      } catch (const InvalidPacket&) {
        if (op != Op::Receive) {
          throw;
        }

        error = std::make_error_code(std::errc::invalid_argument);
      } catch (const std::system_error& e) {
        error = e.code();
      }

      // The counter only tracks checked offers. After saturation copy
      // each receive so a later outcome can still replace the last one.
      if (op == Op::Receive && (offers == UINT64_MAX || offers != endpoint_->Installs().offers)) WriteInstalls();
    }

    if (const auto* image = endpoint_->Pending()) {
      // No status or reply crosses the bridge until the decoder returns.
      output.Byte(4);
      output.Long(image->ticket);
      output.Position(image->snapshot.position);
      output.Byte(image->download.has_value());
      output.Bytes(image->State());
      return;
    }

    ReplicaView view;
    const auto status = endpoint_->driver().GetView(view);
    if (op == Op::Snapshot || op == Op::PublishCapture) {
      WriteSave(static_cast<bool>(status));
      if (status) {
        output.Bytes(status.message());
        return;
      }
    }
    if (status && op == Op::Complete) {
      // A completion can stop the driver after consuming the ticket.
      WriteTransfers(before);
      output.Byte(6);
      output.Bytes(status.message());
      return;
    }
    CheckDriver(status);

    // TakeRequests finishes encoding before we count the packet. The
    // frame size check below includes the optional sender report.
    const auto updates = endpoint_->TakeUpdates();
    const auto requests = endpoint_->TakeRequests();
    WriteTransfers(before);

    // Only the private file can fail for lack of space and still leave
    // a usable driver. Return the alarm from that same owner turn.
    if (op == Op::PublishCapture && error == std::errc::no_space_on_device) {
      const auto retry = endpoint_->CaptureBackoff(view.snapshot.index, now);
      if (!retry) throw std::logic_error("Missing snapshot retry deadline");
      index = retry->retry_ms.value_or(0);
      output.Byte(7);  // NativeDriver.Response.SNAPSHOT_FULL
    } else {
      output.Byte(Code(op, error, view));
    }
    output.Bytes(error ? error.message() : "");
    output.Long(index);
    output.Bytes(reply);
    WriteView(view);

    // Check the whole turn before copying any command or packet into
    // the Java reply. A per-field limit alone misses large fan-outs.
    const auto size = ReplyBytes(output.data.size(), updates, requests);
    output.data.reserve(size);
    for (const auto& update : updates) {
      output.Byte(static_cast<uint8_t>(update.kind));
      output.Position(update.position);
      // Java already owns the decoded image. Only commands need bytes.
      if (update.kind == peer::Update::Kind::kCommand) {
        output.Bytes(update.data);
      }
    }
    output.Byte(0);

    output.Count(requests.size());
    for (const auto& request : requests) {
      output.Long(request.id);
      // The owner sets the deadline from the driver's call kind. Keep
      // packet framing private to the native encoder.
      output.Byte(static_cast<uint8_t>(request.kind));
      output.Bytes(request.peer);
      output.Bytes(request.packet);
      if (request.credit) {
        // The endpoint queues at most one image. Keep the reservation
        // until the owner gives this packet to the Java transport.
        if (offer_) throw std::logic_error("Two snapshot offers in one turn");
        offer_id_ = request.id;
        offer_ = request.credit;
      }
    }

    if (output.data.size() != size) throw std::logic_error("Inconsistent Raft reply size");
  }

  std::error_code Event(Op op, TimeMs now, Reader input, uint64_t& index, std::string& reply) {
    auto& driver = endpoint_->driver();
    switch (op) {
      case Op::Tick:
        return driver.Tick(now);
      case Op::Submit: {
        const auto term = input.Number();
        LogPosition position{};
        auto error = driver.Submit(now, term, input.data, position);
        index = position.index;
        return error;
      }
      case Op::Read:
      case Op::ReadMembership: {
        const auto term = input.Number();
        input.End();

        Read read;
        auto error = op == Op::Read ? driver.BeginReadQuorum(now, term, std::get<ReadQuorum>(read))
                                    : driver.BeginMembershipRead(now, term, read.emplace<MembershipRead>());
        if (!error) {
          index = ++sequence_;
          reads_.emplace(index, std::move(read));
        }

        return error;
      }
      case Op::CheckApplied: {
        const auto group = input.Name();
        const auto position = input.Position();
        input.End();

        return driver.CheckApplied(group, position);
      }
      case Op::CheckRead:
      case Op::CancelRead: {
        const auto id = input.Number();
        std::error_code error;
        if (op == Op::CheckRead) {
          error = CheckRead(reads_.at(id), reply);
        }

        if (error != std::errc::resource_unavailable_try_again) {
          reads_.erase(id);
        }

        return error;
      }
      case Op::Receive: {
        const auto sender = input.Name();
        reply = endpoint_->Receive(now, sender, input.data);
        return {};
      }
      case Op::Complete: {
        const auto sender = input.Name();
        const auto id = input.Number();
        return endpoint_->Complete(now, sender, id, input.data);
      }
      case Op::Voters: {
        MembershipView expected;
        expected.group = input.Name();
        expected.term = input.Number();
        expected.configuration_index = input.Number();
        expected.voters.peers = input.Peers();
        auto target = input.Peers();
        input.End();

        return driver.ChangeVoters(now, expected, std::move(target));
      }
      case Op::Transfer: {
        const auto term = input.Number();
        return driver.TransferLeadership(now, term, input.Name());
      }
      default:
        throw InvalidPacket();
    }
  }

  // The status below can already show a newer list on disk. Return the
  // voters at the apply cursor that passed the read check.
  std::error_code CheckRead(const Read& read, std::string& reply) const {
    auto& driver = endpoint_->driver();
    if (auto* data = std::get_if<ReadQuorum>(&read)) {
      return driver.CheckReadQuorum(*data);
    }

    MembershipView view;
    if (auto ec = driver.CheckMembershipRead(std::get<MembershipRead>(read), view)) {
      return ec;
    }

    Writer result;
    result.Bytes(view.group);
    result.Long(view.term);
    result.Long(view.applied);
    result.Long(view.configuration_index);
    result.Peers(view.voters.peers);
    result.Peers(view.voters.old_peers);
    if (view.target) {
      result.Peers(*view.target);
    } else {
      result.Count(0);
    }

    reply = std::move(result.data);
    return {};
  }

  void Open(TimeMs now, Reader input) {
    ReplicaConfig config;
    config.group_id = input.Name();
    config.local_peer = input.Name();
    config.initial_voters.peers = input.Peers();
    const auto path = input.Bytes();
    const bool create = input.Byte();
    auto format = input.Bytes(peer::kName);

    DriverOptions options;
    options.seed = input.Number();
    options.election_timeout_ms = input.Number(4);
    options.election_jitter_ms = input.Number(4);
    options.heartbeat_ms = input.Number(4);
    input.End();

    endpoint_ = std::make_unique<peer::Endpoint>(std::move(config), options, path, create, std::move(format), now,
                                                 std::exchange(receiver_, std::nullopt));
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
    output.Long(endpoint_->driver().NextDeadline().value());

    // Neither the tip nor the snapshot has to belong to the current term.
    output.Long(view.snapshot.term);
    output.Long(view.last_log.term);
  }

  std::unique_ptr<peer::Endpoint> endpoint_;
  std::optional<peer::OfferLane> receiver_;
  SnapshotJob capture_;
  uint64_t offer_id_ = 0;
  detail::OfferCredit offer_;
  uint64_t sequence_ = 0;
  std::map<uint64_t, Read> reads_;
};

}  // namespace
}  // namespace quorumkit::raft::java

using quorumkit::raft::detail::OfferCredit;
using quorumkit::raft::java::Bridge;
using quorumkit::raft::peer::OfferPool;

extern "C" {

[[gnu::visibility("default")]] OfferPool* qk_java_raft_transfer_pool(uint32_t jobs, uint64_t bytes, uint32_t copies,
                                                                     uint32_t turn, int32_t shared) noexcept {
  try {
    const auto clock = shared ? OfferPool::Clock::kSharedTicks : OfferPool::Clock::kMonotonic;
    return new OfferPool({jobs, bytes, copies, turn}, clock);
  } catch (...) {
    return nullptr;
  }
}

[[gnu::visibility("default")]] void qk_java_raft_transfer_close(OfferPool* pool) noexcept { delete pool; }

// A reporter borrows the pool independently of any voter handle. Copy
// all five fields from one sample or leave the Java output untouched.
[[gnu::visibility("default")]] int32_t qk_java_raft_transfer_usage(const OfferPool* pool, uint64_t* out) noexcept {
  if (!pool || !out) return QUORUMKIT_RAFT_PEER_INVALID;
  const auto usage = pool->Usage();
  if (!usage) return QUORUMKIT_RAFT_PEER_EMPTY;

  out[0] = usage->jobs;
  out[1] = usage->bytes;
  out[2] = usage->peak_jobs;
  out[3] = usage->peak_bytes;
  out[4] = usage->waiting;
  return QUORUMKIT_RAFT_PEER_OK;
}

[[gnu::visibility("default")]] int32_t qk_java_raft_attach_transfer_pool(quorumkit::java::Handle* voter,
                                                                         const OfferPool* pool,
                                                                         int32_t incoming) noexcept {
  auto* bridge = dynamic_cast<Bridge*>(voter);
  if (!bridge || !pool || (incoming != 0 && incoming != 1)) return QUORUMKIT_RAFT_PEER_INVALID;
  try {
    bridge->Share(*pool, incoming != 0);
    return QUORUMKIT_RAFT_PEER_OK;
  } catch (const std::invalid_argument&) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  } catch (...) {
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

[[gnu::visibility("default")]] OfferCredit* qk_java_raft_transfer_hold(quorumkit::java::Handle* voter,
                                                                       uint64_t id) noexcept {
  auto* bridge = dynamic_cast<Bridge*>(voter);
  return bridge ? bridge->Hold(id) : nullptr;
}

[[gnu::visibility("default")]] void qk_java_raft_transfer_release(OfferCredit* hold) noexcept { delete hold; }

[[gnu::visibility("default")]] void qk_java_raft_stop_owner(quorumkit::java::Handle* voter) noexcept {
  if (auto* bridge = dynamic_cast<Bridge*>(voter)) bridge->StopOwner();
}

[[gnu::visibility("default")]] quorumkit_raft_capture_pool* qk_java_raft_pool(uint32_t jobs, uint64_t memory,
                                                                              uint64_t staging, uint64_t reserve,
                                                                              uint64_t rate, uint64_t burst) noexcept {
  const quorumkit_raft_capture_limits limits{jobs, memory, staging, reserve, rate, burst};
  quorumkit_raft_capture_pool* pool = nullptr;
  const auto status = quorumkit_raft_capture_pool_open(&limits, &pool);
  return status == QUORUMKIT_RAFT_PEER_OK ? pool : nullptr;
}

[[gnu::visibility("default")]] void qk_java_raft_pool_close(quorumkit_raft_capture_pool* pool) noexcept {
  quorumkit_raft_capture_pool_close(pool);
}

// The borrow of the shared pool ends before Java calls the codec.
// The selected voter keeps the permit until Java returns its buffers.
[[gnu::visibility("default")]] int32_t qk_java_raft_reserve_capture(quorumkit::java::Handle* voter,
                                                                    const quorumkit_raft_capture_pool* pool,
                                                                    uint64_t now, const char* data, int64_t size,
                                                                    uint64_t* out) noexcept {
  auto* bridge = dynamic_cast<Bridge*>(voter);
  if (!bridge || !pool || !data || size < 0 || !out) return QUORUMKIT_RAFT_PEER_INVALID;
  try {
    return bridge->Reserve(*pool, now, quorumkit::raft::peer::Reader{std::string_view(data, size)}, out);
  } catch (const quorumkit::raft::peer::InvalidPacket&) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  } catch (const std::bad_alloc&) {
    return QUORUMKIT_RAFT_PEER_BUSY;
  } catch (...) {
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

[[gnu::visibility("default")]] void qk_java_raft_release_capture(quorumkit::java::Handle* voter) noexcept {
  if (auto* bridge = dynamic_cast<Bridge*>(voter)) bridge->ReleaseCapture();
}

#ifdef QUORUMKIT_RAFT_BACKUP
[[gnu::visibility("default")]] quorumkit::java::Handle* qk_java_raft_export() noexcept {
  try {
    return new quorumkit::raft::java::Export();
  } catch (...) {
    return nullptr;
  }
}

// The job is a separate allocation. The image stays in native memory
// through the handoff. Only the term and index cross into Java.
[[gnu::visibility("default")]] int32_t qk_java_raft_pin(quorumkit::java::Handle* voter, quorumkit::java::Handle* job,
                                                        uint64_t* cut) noexcept {
  auto* bridge = dynamic_cast<Bridge*>(voter);
  auto* copy = dynamic_cast<quorumkit::raft::java::Export*>(job);
  if (!bridge || !copy || !cut) return 2;
  try {
    return bridge->Pin(*copy, cut);
  } catch (const std::invalid_argument&) {
    return 2;
  } catch (const std::bad_alloc&) {
    return 2;
  } catch (...) {
    return 3;
  }
}
#endif

// A retired voter has already stopped. This call takes the store lock
// without starting an election or registering a transport route.
[[gnu::visibility("default")]] int32_t qk_java_raft_retire(const char* data, int64_t size) noexcept {
  namespace raft = quorumkit::raft;
  try {
    raft::peer::Reader input{std::string_view(data, size)};
    const auto path = input.Bytes();
    const auto local = input.Name();
    raft::MembershipView view;
    view.group = input.Name();
    view.term = input.Number();
    view.applied = input.Number();
    view.configuration_index = input.Number();
    view.voters.peers = input.Peers();
    input.End();

    return raft::peer::Store::Retire(path, local, view) ? 0 : 1;
  } catch (...) {
    return 2;
  }
}

// A planning call owns no driver. Java numbers both lists and the available
// peers together and passes each array with its length.
[[gnu::visibility("default")]] int32_t qk_java_raft_can_lose(const uint64_t* voters, int32_t count,
                                                             const uint64_t* old_voters, int32_t old_count,
                                                             const uint64_t* available, int32_t up,
                                                             int32_t losses) noexcept {
  const quorumkit_raft_configuration configuration{voters, static_cast<size_t>(count), old_voters,
                                                   static_cast<size_t>(old_count)};
  return quorumkit_raft_can_lose(configuration, available, up, losses);
}

[[gnu::visibility("default")]] quorumkit::java::Handle* qk_java_create() noexcept {
  try {
    return new Bridge();
  } catch (...) {
    return nullptr;
  }
}
}
