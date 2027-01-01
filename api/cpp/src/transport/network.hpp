#pragma once

#include <atomic>
#include <boost/asio/io_context.hpp>
#include <boost/asio/steady_timer.hpp>
#include <chrono>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "identity.hpp"
#include "quorumkit/transport.h"

namespace quorumkit::transport {

using Clock = std::chrono::steady_clock;
using Result = quorumkit_transport_result;
using Kind = quorumkit_transport_kind;
using Tcp = boost::asio::ip::tcp;

constexpr size_t kPacket = 68 * 1024 * 1024;

class Connection;

struct Message {
  Kind kind;
  uint64_t number;
  std::string peer;
  std::string data;
};

// Charge each connection to one direction for its lifetime. A full
// receive queue must still leave room to make calls to other peers.
struct Budget {
  size_t connections = 0;
  size_t bytes = 0;
  std::map<std::string, size_t> active;
};

class Network {
 public:
  Network(std::string group, std::string local, const char* directory, uint32_t timeout_ms);
  void Listen();
  Result Send(const char* peer, std::string_view data, uint64_t& number);
  Result Reply(uint64_t number, std::string_view data);
  Result Expire(uint64_t number);
  Result Cancel(uint64_t number);
  Result Next(uint32_t wait_ms, quorumkit_transport_event& event);
  void Wake();

 private:
  friend class Connection;

  void Accept();
  const std::string group_;
  const std::string local_;
  const std::chrono::milliseconds timeout_;
  Identity identity_;

  // Destroy the I/O handlers and their sockets before the budgets.
  Budget outgoing_;
  Budget incoming_;
  boost::asio::io_context loop_;
  Tcp::acceptor listener_{loop_};
  boost::asio::steady_timer retry_{loop_};
  std::atomic_flag posted_{};
  bool wake_ = false;

  std::map<uint64_t, std::shared_ptr<Connection>> waiting_;
  std::map<std::string, std::shared_ptr<Connection>> idle_;
  std::optional<Message> message_;
};

}  // namespace quorumkit::transport
