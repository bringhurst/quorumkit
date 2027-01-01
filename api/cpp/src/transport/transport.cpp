#include "quorumkit/transport.h"

#include <atomic>
#include <cstring>
#include <memory>
#include <thread>

#include "network.hpp"

using quorumkit::transport::Network;
using quorumkit::transport::Result;

struct quorumkit_transport {
  const std::thread::id owner = std::this_thread::get_id();
  std::atomic<bool> stopped = false;
  Network network;

  quorumkit_transport(const char* group, const char* local, const char* directory, uint32_t timeout_ms)
      : network(group, local, directory, timeout_ms) {}
};

namespace {

bool Name(const char* value) { return value && value[0] && strnlen(value, 257) <= 256; }

bool Packet(const uint8_t* data, size_t size) { return size <= quorumkit::transport::kPacket && (!size || data); }

std::string_view View(const uint8_t* data, size_t size) {
  return size ? std::string_view(reinterpret_cast<const char*>(data), size) : std::string_view{};
}

template <class Action>
Result Run(quorumkit_transport* transport, Action action) {
  if (!transport || transport->owner != std::this_thread::get_id()) {
    return QUORUMKIT_TRANSPORT_INVALID;
  }
  if (transport->stopped) {
    return QUORUMKIT_TRANSPORT_STOPPED;
  }

  try {
    return action(transport->network);
  } catch (...) {
    transport->stopped = true;
    return QUORUMKIT_TRANSPORT_STOPPED;
  }
}

}  // namespace

Result quorumkit_transport_open(const char* group, const char* local, const char* directory, uint32_t timeout_ms,
                                quorumkit_transport** out) {
  if (!Name(group) || !Name(local) || !directory || !*directory || !timeout_ms || timeout_ms > 60000 || !out) {
    return QUORUMKIT_TRANSPORT_INVALID;
  }

  std::unique_ptr<quorumkit_transport> transport;
  try {
    transport = std::make_unique<quorumkit_transport>(group, local, directory, timeout_ms);
  } catch (...) {
    return QUORUMKIT_TRANSPORT_CONFIG;
  }

  try {
    transport->network.Listen();
    *out = transport.release();
    return QUORUMKIT_TRANSPORT_OK;
  } catch (...) {
    return QUORUMKIT_TRANSPORT_LISTEN;
  }
}

Result quorumkit_transport_send(quorumkit_transport* transport, const char* peer, const uint8_t* data, size_t size,
                                uint64_t* number) {
  if (!Name(peer) || !Packet(data, size) || !number) {
    return QUORUMKIT_TRANSPORT_INVALID;
  }

  return Run(transport, [&](Network& net) { return net.Send(peer, View(data, size), *number); });
}

Result quorumkit_transport_next(quorumkit_transport* transport, uint32_t wait_ms, quorumkit_transport_event* out) {
  if (!out) {
    return QUORUMKIT_TRANSPORT_INVALID;
  }

  return Run(transport, [&](Network& net) { return net.Next(wait_ms, *out); });
}

Result quorumkit_transport_reply(quorumkit_transport* transport, uint64_t number, const uint8_t* data, size_t size) {
  if (!number || !Packet(data, size)) {
    return QUORUMKIT_TRANSPORT_INVALID;
  }

  return Run(transport, [&](Network& net) { return net.Reply(number, View(data, size)); });
}

Result quorumkit_transport_expire(quorumkit_transport* transport, uint64_t number) {
  if (!number) {
    return QUORUMKIT_TRANSPORT_INVALID;
  }

  return Run(transport, [&](Network& net) { return net.Expire(number); });
}

Result quorumkit_transport_cancel(quorumkit_transport* transport, uint64_t number) {
  if (!number) {
    return QUORUMKIT_TRANSPORT_INVALID;
  }

  return Run(transport, [&](Network& net) { return net.Cancel(number); });
}

void quorumkit_transport_wake(quorumkit_transport* transport) {
  if (transport) {
    try {
      transport->network.Wake();
    } catch (...) {
      transport->stopped = true;
    }
  }
}

void quorumkit_transport_close(quorumkit_transport* transport) { delete transport; }
