#include "link.hpp"

#include <deque>
#include <map>
#include <optional>
#include <stdexcept>
#include <utility>

#include "quorumkit/transport.h"

// A opens two streams to B. Which Raft call did B answer? Keep the
// driver's ticket on A, indexed by the transport's local call number.
// A new open starts with a new transport and an empty table.
namespace quorumkit::raft::peer {
namespace {

using Result = quorumkit_transport_result;
using Transport = std::unique_ptr<quorumkit_transport, decltype(&quorumkit_transport_close)>;

void Check(Result result) {
  if (result != QUORUMKIT_TRANSPORT_OK) {
    throw std::runtime_error("Raft transport stopped");
  }
}

struct Ticket {
  std::string destination;
  uint64_t id;
};

class Tls final : public Link {
 public:
  explicit Tls(Transport transport) : transport_(std::move(transport)) {}

  void Wait(uint32_t wait_ms) override {
    if (event_) {
      return;
    }

    quorumkit_transport_event event;
    const auto result = quorumkit_transport_next(transport_.get(), refused_.empty() ? wait_ms : 0, &event);
    if (result != QUORUMKIT_TRANSPORT_IDLE) {
      Check(result);
      event_ = event;
    }
  }

  std::error_code Step(Endpoint& endpoint, TimeMs now) override {
    if (!refused_.empty()) {
      auto ticket = std::move(refused_.front());
      refused_.pop_front();
      return endpoint.Complete(now, ticket.destination, ticket.id, {});
    }

    if (!event_) {
      return endpoint.driver().Tick(now);
    }

    const auto event = *std::exchange(event_, std::nullopt);
    const std::string_view packet(reinterpret_cast<const char*>(event.data), event.size);
    if (event.kind == QUORUMKIT_TRANSPORT_REQUEST) {
      return Receive(endpoint, now, event, packet);
    }

    auto ticket = pending_.extract(event.number);
    if (!ticket || ticket.mapped().destination != event.peer) {
      throw std::logic_error("Unknown Raft transport call");
    }

    // Lost calls, timeouts and TLS failures carry an empty packet.
    return endpoint.Complete(now, event.peer, ticket.mapped().id, packet);
  }

  bool HasReply() const override { return reply_to_ != 0; }

  // The transport request stays pinned across preparation. Flush can
  // send this reply only after the owner confirms activation.
  void Hold(std::string reply) override { reply_ = std::move(reply); }

  void Flush(const std::vector<Call>& calls) override {
    if (HasReply()) {
      const auto* bytes = reinterpret_cast<const uint8_t*>(reply_.data());
      const auto result = quorumkit_transport_reply(transport_.get(), reply_to_, bytes, reply_.size());
      if (result == QUORUMKIT_TRANSPORT_BUSY) {
        Check(quorumkit_transport_cancel(transport_.get(), reply_to_));
      } else if (result != QUORUMKIT_TRANSPORT_EXPIRED) {
        Check(result);
      }

      reply_to_ = 0;
      reply_.clear();
    }

    for (const auto& call : calls) {
      Send(call);
    }
  }

 private:
  std::error_code Receive(Endpoint& endpoint, TimeMs now, const quorumkit_transport_event& event,
                          std::string_view packet) {
    try {
      reply_ = endpoint.Receive(now, event.peer, packet);
      reply_to_ = event.number;
      return {};
    } catch (const InvalidPacket&) {
      // A bad packet ends only this exchange.
    } catch (const std::system_error& error) {
      if (error.code() != std::errc::invalid_argument && error.code() != std::errc::bad_message &&
          error.code() != std::errc::message_size && error.code() != std::errc::operation_not_supported) {
        throw;
      }
    }

    Check(quorumkit_transport_cancel(transport_.get(), event.number));
    return {};
  }

  void Send(const Call& call) {
    const auto* bytes = reinterpret_cast<const uint8_t*>(call.packet.data());
    uint64_t number;
    const auto result =
        quorumkit_transport_send(transport_.get(), call.peer.c_str(), bytes, call.packet.size(), &number);
    if (result == QUORUMKIT_TRANSPORT_BUSY || result == QUORUMKIT_TRANSPORT_INVALID) {
      // A route can be down or missing. Complete the failure on the
      // next step, outside this batch of application updates.
      refused_.push_back({call.peer, call.id});
      return;
    }

    Check(result);
    pending_.emplace(number, Ticket{call.peer, call.id});
  }

  Transport transport_;
  std::map<uint64_t, Ticket> pending_;
  std::deque<Ticket> refused_;
  std::optional<quorumkit_transport_event> event_;
  uint64_t reply_to_ = 0;
  std::string reply_;
};

}  // namespace

quorumkit_raft_peer_result Connect(const ReplicaConfig& config, const char* directory, uint32_t timeout_ms,
                                   std::unique_ptr<Link>& link) {
  quorumkit_transport* raw;
  const auto result =
      quorumkit_transport_open(config.group_id.c_str(), config.local_peer.c_str(), directory, timeout_ms, &raw);
  if (result == QUORUMKIT_TRANSPORT_LISTEN) {
    return QUORUMKIT_RAFT_PEER_LISTEN;
  }
  if (result != QUORUMKIT_TRANSPORT_OK) {
    return QUORUMKIT_RAFT_PEER_CONFIG;
  }

  link = std::make_unique<Tls>(Transport(raw, quorumkit_transport_close));
  return QUORUMKIT_RAFT_PEER_OK;
}

}  // namespace quorumkit::raft::peer
