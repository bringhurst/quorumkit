#pragma once

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>

#include "pipes.h"
#include "quorumkit/raft/peer.hpp"

namespace shop {

// Which request did B answer? Keep the ticket here. The launcher sees
// only its number and gives us the name on B's private pipe.
class Pipes {
  using Peer = quorumkit::raft::Peer;

 public:
  void Step(Peer& peer) {
    if (!Serve(peer)) {
      throw std::runtime_error("Launcher stopped before the sale");
    }
  }

  void Report(Peer& peer, const std::string& local, const std::string& sign) {
    Send('D', local, 0, sign);
    while (Serve(peer)) {
    }
  }

 private:
  static void Send(char kind, const std::string& to, uint64_t call, const std::string& data) {
    if (to.size() != 1 ||
        !shop_send(kind, to.front(), call, {reinterpret_cast<const uint8_t*>(data.data()), data.size()})) {
      throw std::runtime_error("Cannot write to launcher");
    }
  }

  bool Serve(Peer& peer) {
    for (const auto& request : peer.TakeRequests()) {
      const auto number = request.ticket.Number();
      pending_.emplace(number, request.ticket);
      Send('Q', request.destination, number, request.data);
    }

    shop_frame frame;
    const auto deadline = peer.GetStatus().deadline_ms;
    const auto now = Peer::Now();
    const auto kind = shop_poll(deadline > now ? deadline - now : 0, &frame);
    if (kind == SHOP_END) {
      return false;
    }
    if (kind == SHOP_TIMER) {
      peer.Tick();
      return true;
    }
    if (kind == SHOP_ERROR) {
      throw std::runtime_error("Invalid frame from launcher");
    }

    std::string data(frame.size, '\0');
    if (!shop_read(data.data(), data.size())) {
      throw std::runtime_error("Short packet from launcher");
    }

    if (kind == SHOP_REQUEST) {
      Send('R', frame.sender, frame.call, peer.Receive(frame.sender, data));
    } else {
      peer.Complete(pending_.at(frame.call), frame.sender, data);
      pending_.erase(frame.call);
    }

    return true;
  }

  std::map<uint64_t, Peer::Ticket> pending_;
};

}  // namespace shop
