#include "network.hpp"

#include <array>
#include <boost/asio/post.hpp>
#include <boost/asio/read.hpp>
#include <boost/asio/ssl/stream.hpp>
#include <boost/asio/write.hpp>
#include <utility>

#include "../instance.hpp"
#include "record_io.hpp"

// Can a slow C stop A from answering B? Each stream carries one exchange
// at a time. The owner's next call drives all streams and their timers.
// Put one idle stream per destination aside for the next heartbeat.
namespace quorumkit::transport {
namespace {

namespace asio = boost::asio;
using Stream = asio::ssl::stream<Tcp::socket>;
using Error = boost::system::error_code;

constexpr size_t kConnections = 1024;
constexpr size_t kPerPeer = 8;
constexpr size_t kBytes = 128 * 1024 * 1024;
constexpr size_t kSuffix = 12;  // Call number and payload size.

std::string Prefix(bool request, const std::string& group, const std::string& from, const std::string& to) {
  bytes::Writer out;
  out.data = request ? "QK1Q" : "QK1R";
  out.Bytes(group);
  out.Bytes(from);
  out.Bytes(to);
  return std::move(out.data);
}

}  // namespace

class Connection : public std::enable_shared_from_this<Connection> {
 public:
  Connection(Network& net, Tcp::socket socket, bool client)
      : net_(net),
        client_(client),
        budget_(client ? net.outgoing_ : net.incoming_),
        stream_(std::move(socket), net.identity_.context()),
        timer_(net.loop_) {
    ++budget_.connections;
  }

  ~Connection() {
    --budget_.connections;
    budget_.bytes -= payload_.size();
    if (counted_) {
      --budget_.active.at(peer_);
    }
  }

  void Accept() {
    Arm(net_.timeout_);
    Handshake();
  }

  void Call(const std::string& peer, uint64_t number, std::string_view data) {
    number_ = wire_ = number;
    Arm(net_.timeout_);
    Assign(data);
    if (counted_) {
      Write();
      return;
    }

    peer_ = peer;
    Count();
    const auto& route = net_.identity_.at(peer);
    stream_.next_layer().async_connect(route.address, [self = shared_from_this()](Error error) {
      if (self->Ready(error)) {
        self->Handshake();
      }
    });
  }

  Result Reply(std::string_view data) {
    if (client_) {
      return QUORUMKIT_TRANSPORT_EXPIRED;
    }

    if (Expired()) {
      Close();
      return QUORUMKIT_TRANSPORT_EXPIRED;
    }
    if (data.size() > kBytes - budget_.bytes) {
      return QUORUMKIT_TRANSPORT_BUSY;
    }

    net_.waiting_.erase(number_);
    number_ = 0;
    Assign(data);
    Write();
    return QUORUMKIT_TRANSPORT_OK;
  }

  bool Expired() const { return Clock::now() >= timer_.expiry(); }

  Result Expire() {
    if (!client_) return QUORUMKIT_TRANSPORT_EXPIRED;

    // Only Next may replace the last borrowed event. Shorten the timer
    // here. A ready socket callback checks the same deadline before use.
    if (!closed_ && !Expired()) Arm(Clock::duration::zero());
    return QUORUMKIT_TRANSPORT_OK;
  }

  void Close(std::optional<Kind> failure = QUORUMKIT_TRANSPORT_LOST) {
    if (closed_) {
      // An owner deadline can cancel a timed-out write before the
      // socket returns its buffer. Suppress that pending event too.
      if (!failure && failure_) {
        failure_.reset();
        net_.waiting_.erase(number_);
      }
      return;
    }

    closed_ = true;
    timer_.cancel();
    Error ignored;
    stream_.next_layer().close(ignored);

    if (number_) {
      if (client_) failure_ = failure;
      if (!failure_) net_.waiting_.erase(number_);
    } else if (client_) {
      auto idle = net_.idle_.find(peer_);
      if (idle != net_.idle_.end() && idle->second.get() == this) {
        net_.idle_.erase(idle);
      }
    }

    // Closing the socket cancels its I/O. The pending operation can
    // still borrow payload_ until its completion runs on this loop.
    if (!borrowed_) FinishClose();
  }

 private:
  void ReleasePayload() {
    budget_.bytes -= payload_.size();
    std::string{}.swap(payload_);
  }

  void FinishClose() {
    // The host can spend the same transfer credit on its next call
    // as soon as it sees this event. Free the old bytes first.
    ReleasePayload();
    if (failure_) {
      net_.waiting_.erase(number_);
      net_.message_.emplace(*failure_, number_, peer_, std::string{});
    }
  }

  bool Returned(Error error) {
    borrowed_ = false;
    if (closed_) {
      FinishClose();
      return false;
    }
    return Ready(error);
  }

  void Count() {
    ++budget_.active[peer_];
    counted_ = true;
  }

  void Arm(Clock::duration duration) {
    timer_.expires_after(duration);
    timer_.async_wait([self = shared_from_this()](Error error) {
      if (!error && self->Expired()) {
        self->Close(QUORUMKIT_TRANSPORT_TIMEOUT);
      }
    });
  }

  // A completion can race the timer in the ready queue. Check the clock
  // again before using the bytes or reporting a successful call.
  bool Ready(Error error, Kind failure = QUORUMKIT_TRANSPORT_LOST) {
    if (Expired()) {
      Close(QUORUMKIT_TRANSPORT_TIMEOUT);
    } else if (error) {
      Close(failure);
    }

    return !closed_;
  }

  void Handshake() {
    const auto role = client_ ? Stream::client : Stream::server;
    stream_.async_handshake(role, [self = shared_from_this()](Error error) {
      if (self->Ready(error, QUORUMKIT_TRANSPORT_AUTH)) {
        self->Connected();
      }
    });
  }

  void Connected() {
    auto name = net_.identity_.Authenticate(stream_.native_handle());
    if (name.empty() || name == net_.local_ || (client_ && name != peer_)) {
      Close(QUORUMKIT_TRANSPORT_AUTH);
      return;
    }

    if (client_) {
      Write();
      return;
    }

    if (budget_.active[name] >= kPerPeer) {
      Close();
      return;
    }

    peer_ = std::move(name);
    Count();
    ReadHeader();
  }

  void Assign(std::string_view data) {
    payload_.assign(data);
    budget_.bytes += payload_.size();
  }

  void Write() {
    bytes::Writer out;
    out.data = Prefix(client_, net_.group_, net_.local_, peer_);
    out.Long(wire_);
    out.Count(payload_.size());
    header_ = std::move(out.data);

    const std::array<asio::const_buffer, 2> buffers{asio::buffer(header_), asio::buffer(payload_)};
    borrowed_ = true;
    asio::async_write(stream_, buffers, [self = shared_from_this()](Error error, size_t) {
      if (self->Returned(error)) {
        self->Written();
      }
    });
  }

  void Written() {
    ReleasePayload();
    if (!client_) {
      Arm(2 * net_.timeout_);
    }

    ReadHeader();
  }

  // The roster determines the exact header length before any allocation.
  void ReadHeader() {
    expected_ = Prefix(!client_, net_.group_, peer_, net_.local_);
    header_.resize(expected_.size() + kSuffix);
    asio::async_read(stream_, asio::buffer(header_), [self = shared_from_this()](Error error, size_t) {
      if (self->Ready(error)) {
        self->ReadBody();
      }
    });
  }

  void ReadBody() {
    bytes::Reader suffix{std::string_view(header_).substr(expected_.size())};
    const auto call = suffix.Number();
    const auto size = suffix.Number(4);
    if (!header_.starts_with(expected_) || !call || (client_ && call != wire_) || (!client_ && call <= wire_) ||
        size > kPacket || size > kBytes - budget_.bytes) {
      Close();
      return;
    }

    if (!client_ && wire_) {
      // A new request ended the wait for the next heartbeat.
      Arm(net_.timeout_);
    }

    wire_ = call;
    payload_.resize(size);
    budget_.bytes += size;
    borrowed_ = true;
    asio::async_read(stream_, asio::buffer(payload_), [self = shared_from_this()](Error error, size_t) {
      if (self->Returned(error)) {
        self->Deliver();
      }
    });
  }

  void Deliver() {
    if (!client_) {
      // Two callers can use the same wire number. Give the application
      // a fresh reply handle that identifies just this exchange.
      number_ = NewInstance();
      net_.waiting_.emplace(number_, shared_from_this());
    }

    budget_.bytes -= payload_.size();
    const auto kind = client_ ? QUORUMKIT_TRANSPORT_REPLY : QUORUMKIT_TRANSPORT_REQUEST;
    net_.message_.emplace(kind, number_, peer_, std::exchange(payload_, {}));

    if (client_) {
      net_.waiting_.erase(number_);
      number_ = 0;
      if (net_.idle_.emplace(peer_, shared_from_this()).second) {
        Arm(net_.timeout_);
      } else {
        Close();
      }
    }
  }

  Network& net_;
  const bool client_;
  Budget& budget_;
  Stream stream_;
  asio::steady_timer timer_;
  bool closed_ = false;
  bool borrowed_ = false;
  std::optional<Kind> failure_;
  bool counted_ = false;
  uint64_t number_ = 0;
  uint64_t wire_ = 0;
  std::string peer_;
  std::string expected_;
  std::string header_;
  std::string payload_;
};

Network::Network(std::string group, std::string local, const char* directory, uint32_t timeout_ms)
    : group_(std::move(group)), local_(std::move(local)), timeout_(timeout_ms), identity_(directory, local_) {}

void Network::Listen() {
  const auto& address = identity_.at(local_).address;
  listener_.open(address.protocol());
  listener_.set_option(Tcp::acceptor::reuse_address(true));
  listener_.bind(address);
  listener_.listen();
  Accept();
}

void Network::Accept() {
  listener_.async_accept([this](Error error, Tcp::socket socket) {
    if (error || incoming_.connections >= kConnections) {
      // Let existing calls finish before trying another file descriptor.
      retry_.expires_after(std::chrono::milliseconds(50));
      retry_.async_wait([this](Error) { Accept(); });
      return;
    }

    std::make_shared<Connection>(*this, std::move(socket), false)->Accept();
    Accept();
  });
}

Result Network::Send(const char* peer, std::string_view data, uint64_t& number) {
  if (peer == local_ || !identity_.Contains(peer)) {
    return QUORUMKIT_TRANSPORT_INVALID;
  }
  if (data.size() > kBytes - outgoing_.bytes) {
    return QUORUMKIT_TRANSPORT_BUSY;
  }

  std::shared_ptr<Connection> connection;
  if (auto idle = idle_.extract(peer)) {
    if (idle.mapped()->Expired()) {
      idle.mapped()->Close();
    } else {
      connection = std::move(idle.mapped());
    }
  }

  if (!connection) {
    if (outgoing_.connections >= kConnections || outgoing_.active[peer] >= kPerPeer) {
      return QUORUMKIT_TRANSPORT_BUSY;
    }

    connection = std::make_shared<Connection>(*this, Tcp::socket(loop_), true);
  }

  const auto call = NewInstance();
  waiting_.emplace(call, connection);
  connection->Call(peer, call, data);
  number = call;
  return QUORUMKIT_TRANSPORT_OK;
}

Result Network::Reply(uint64_t number, std::string_view data) {
  const auto found = waiting_.find(number);
  if (found == waiting_.end()) {
    return QUORUMKIT_TRANSPORT_EXPIRED;
  }

  auto connection = found->second;
  return connection->Reply(data);
}

Result Network::Expire(uint64_t number) {
  const auto found = waiting_.find(number);
  return found == waiting_.end() ? QUORUMKIT_TRANSPORT_EXPIRED : found->second->Expire();
}

Result Network::Cancel(uint64_t number) {
  const auto found = waiting_.find(number);
  if (found == waiting_.end()) {
    return QUORUMKIT_TRANSPORT_EXPIRED;
  }

  auto connection = found->second;
  connection->Close(std::nullopt);
  return QUORUMKIT_TRANSPORT_OK;
}

Result Network::Next(uint32_t wait_ms, quorumkit_transport_event& event) {
  message_.reset();
  const auto end = Clock::now() + std::chrono::milliseconds(wait_ms);
  size_t steps = 0;
  while (!message_ && !wake_) {
    if (wait_ms == 0) {
      if (++steps > 64 || !loop_.poll_one()) {
        break;
      }
    } else if (Clock::now() >= end || !loop_.run_one_until(end)) {
      break;
    }
  }

  wake_ = false;
  if (!message_) {
    return QUORUMKIT_TRANSPORT_IDLE;
  }

  const auto& m = *message_;
  event = {m.kind, m.number, m.peer.c_str(), reinterpret_cast<const uint8_t*>(m.data.data()), m.data.size()};
  return QUORUMKIT_TRANSPORT_OK;
}

void Network::Wake() {
  if (!posted_.test_and_set()) {
    asio::post(loop_, [this] {
      posted_.clear();
      wake_ = true;
    });
  }
}

}  // namespace quorumkit::transport
