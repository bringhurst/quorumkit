#include "quorumkit/raft/peer.h"

#include <algorithm>
#include <cstring>
#include <thread>
#include <utility>

#include "../../instance.hpp"
#include "../peer_ids.hpp"
#include "endpoint.hpp"

// A has just learned that B saved the sale. What can leave A now?
// Collect the driver's updates and calls after each event. The host applies
// the updates first, outside the native stack. See Raft, sections 5.3 and 7.
namespace raft = quorumkit::raft;
using raft::peer::Endpoint;
using raft::peer::Update;
using Result = quorumkit_raft_peer_result;

namespace {

constexpr size_t kCommand = 64 * 1024 * 1024;
// Leave room for the route, both voter lists and the entry headers.
constexpr size_t kPacket = kCommand + 4 * 1024 * 1024;

bool Name(const char* name) { return name && name[0] && strnlen(name, 257) <= 256; }

bool Valid(quorumkit_raft_bytes bytes, size_t limit) { return bytes.size <= limit && (bytes.size == 0 || bytes.data); }

std::string_view Borrow(quorumkit_raft_bytes bytes) {
  if (!bytes.size) {
    return {};
  }

  return {reinterpret_cast<const char*>(bytes.data), bytes.size};
}

quorumkit_raft_bytes Bytes(const std::string& data) {
  return {reinterpret_cast<const uint8_t*>(data.data()), data.size()};
}

}  // namespace

struct quorumkit_raft_peer {
  const std::thread::id owner = std::this_thread::get_id();
  const uint64_t instance = quorumkit::NewInstance();
  Endpoint endpoint;
  raft::ReplicaView view;
  uint64_t now;
  uint64_t deadline;
  bool stopped = false;
  std::string reply;
  std::vector<Update> updates;
  std::vector<raft::peer::Call> calls;
  size_t cursor = 0;
  bool pending = false;

  quorumkit_raft_peer(raft::ReplicaConfig config, const char* directory, bool create, uint64_t start)
      : endpoint(std::move(config), {}, directory, create, true, start), now(start) {
    Collect();
  }

  void Collect() {
    auto& driver = endpoint.driver();
    raft::peer::CheckDriver(driver.GetView(view));
    deadline = driver.NextDeadline().value();

    updates = endpoint.TakeUpdates();
    calls = endpoint.TakeRequests();
    cursor = 0;
    pending = !updates.empty() || !calls.empty();
  }
};

namespace {

Result Check(const quorumkit_raft_peer* peer) {
  if (!peer || peer->owner != std::this_thread::get_id()) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  return peer->stopped ? QUORUMKIT_RAFT_PEER_STOPPED : QUORUMKIT_RAFT_PEER_OK;
}

Result Open(const char* group, const char* local, const char* directory, const char* const* voters, size_t count,
            uint64_t now, quorumkit_raft_peer** out) {
  if (!out || !Name(group) || !Name(local) || !directory || !*directory || count > 512) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  try {
    raft::ReplicaConfig config{group, local, {}};
    if (voters) {
      auto& peers = config.initial_voters.peers;
      for (size_t i = 0; i < count; ++i) {
        if (!Name(voters[i])) {
          return QUORUMKIT_RAFT_PEER_INVALID;
        }

        peers.emplace_back(voters[i]);
      }

      if (!raft::detail::ValidPeers(peers) || std::ranges::find(peers, local) == peers.end()) {
        return QUORUMKIT_RAFT_PEER_INVALID;
      }
    }

    *out = new quorumkit_raft_peer(std::move(config), directory, voters != nullptr, now);
    return QUORUMKIT_RAFT_PEER_OK;
  } catch (...) {
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

template <typename Event>
std::error_code Invoke(Event& event) {
  try {
    return event();
  } catch (const std::system_error& failure) {
    return failure.code();
  } catch (const raft::peer::InvalidPacket&) {
    return std::make_error_code(std::errc::invalid_argument);
  }
}

// A parse error can leave the driver usable. A disk error can stop it
// with the same error code. Collect checks the driver before releasing
// any effects. Stop on an allocation failure at any point in the event.
template <typename Event>
Result Run(quorumkit_raft_peer* peer, uint64_t now, Event event) {
  if (auto result = Check(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (peer->pending) {
    return QUORUMKIT_RAFT_PEER_NEEDS_DRAIN;
  }
  if (now < peer->now) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  try {
    peer->now = now;
    const auto error = Invoke(event);
    peer->Collect();

    if (!error) {
      return QUORUMKIT_RAFT_PEER_OK;
    }
    if (error == std::errc::operation_not_permitted) {
      return QUORUMKIT_RAFT_PEER_NOT_LEADER;
    }
    if (error == std::errc::invalid_argument || error == std::errc::message_size || error == std::errc::bad_message ||
        error == std::errc::operation_not_supported) {
      return QUORUMKIT_RAFT_PEER_INVALID;
    }
  } catch (...) {
    // No exception may leave the C interface.
  }

  peer->stopped = true;
  return QUORUMKIT_RAFT_PEER_STOPPED;
}

}  // namespace

Result quorumkit_raft_peer_create(const char* group, const char* local, const char* directory,
                                  const char* const* voters, size_t count, uint64_t now, quorumkit_raft_peer** out) {
  if (!voters || !count) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  return Open(group, local, directory, voters, count, now, out);
}

Result quorumkit_raft_peer_reopen(const char* group, const char* local, const char* directory, uint64_t now,
                                  quorumkit_raft_peer** out) {
  return Open(group, local, directory, nullptr, 0, now, out);
}

void quorumkit_raft_peer_close(quorumkit_raft_peer* peer) { delete peer; }

Result quorumkit_raft_peer_next(quorumkit_raft_peer* peer, quorumkit_raft_effect* out) {
  if (!out) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
  if (auto result = Check(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }

  if (peer->cursor < peer->updates.size()) {
    const auto& update = peer->updates[peer->cursor++];
    const auto kind = update.kind == Update::Kind::kCommand ? QUORUMKIT_RAFT_APPLY : QUORUMKIT_RAFT_RESTORE;
    *out = {kind, Bytes(update.data), {update.position.term, update.position.index}, nullptr, {}};
    return QUORUMKIT_RAFT_PEER_OK;
  }

  if (peer->cursor < peer->updates.size() + peer->calls.size()) {
    const auto& call = peer->calls[peer->cursor - peer->updates.size()];
    ++peer->cursor;
    *out = {QUORUMKIT_RAFT_SEND, Bytes(call.packet), {}, call.peer.c_str(), {peer->instance, call.id}};
    return QUORUMKIT_RAFT_PEER_OK;
  }

  peer->pending = false;
  return QUORUMKIT_RAFT_PEER_EMPTY;
}

Result quorumkit_raft_peer_inspect(quorumkit_raft_peer* peer, quorumkit_raft_peer_view* out) {
  if (!out) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
  if (auto result = Check(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (peer->pending) {
    return QUORUMKIT_RAFT_PEER_NEEDS_DRAIN;
  }

  const auto& view = peer->view;
  *out = {view.term, view.committed, view.applied, peer->deadline, view.leader_ready};
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_tick(quorumkit_raft_peer* peer, uint64_t now) {
  return Run(peer, now, [&] { return peer->endpoint.driver().Tick(now); });
}

Result quorumkit_raft_peer_submit(quorumkit_raft_peer* peer, uint64_t now, uint64_t term, quorumkit_raft_bytes command,
                                  quorumkit_raft_log_position* out) {
  if (!out || !Valid(command, kCommand)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  raft::LogPosition position{};
  auto result = Run(peer, now, [&] {
    if (!peer->view.leader_ready) {
      return std::make_error_code(std::errc::operation_not_permitted);
    }

    return peer->endpoint.driver().Submit(now, term, Borrow(command), position);
  });

  if (result == QUORUMKIT_RAFT_PEER_OK) {
    *out = {position.term, position.index};
  }
  return result;
}

Result quorumkit_raft_peer_receive(quorumkit_raft_peer* peer, uint64_t now, const char* sender,
                                   quorumkit_raft_bytes request, quorumkit_raft_bytes* reply) {
  if (!reply || !Name(sender) || !Valid(request, kPacket)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  auto result = Run(peer, now, [&] {
    peer->reply = peer->endpoint.Receive(now, sender, Borrow(request));
    return std::error_code{};
  });

  if (result == QUORUMKIT_RAFT_PEER_OK) {
    *reply = Bytes(peer->reply);
  }
  return result;
}

Result quorumkit_raft_peer_complete(quorumkit_raft_peer* peer, uint64_t now, const char* sender,
                                    quorumkit_raft_ticket ticket, quorumkit_raft_bytes reply) {
  if (!Name(sender) || !Valid(reply, kPacket)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  return Run(peer, now, [&] {
    if (ticket.instance != peer->instance || !ticket.number) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    return peer->endpoint.Complete(now, sender, ticket.number, Borrow(reply));
  });
}

Result quorumkit_raft_peer_snapshot(quorumkit_raft_peer* peer, uint64_t now, quorumkit_raft_bytes state) {
  if (!Valid(state, kCommand)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  return Run(peer, now, [&] { return peer->endpoint.SaveSnapshot(now, Borrow(state)); });
}
