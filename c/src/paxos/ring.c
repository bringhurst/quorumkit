#include "quorumkit/paxos/ring.h"

#include <lean/lean.h>
#include <string.h>

#include "quorumkit/runtime.h"

// Can C hear about A's vote from B? Pass both the pinned route and
// the incoming list of voters to Lean. The host keeps the command.
lean_obj_res quorumkit_lean_ring_route(uint64_t size, uint64_t ballot, lean_obj_arg path);
lean_obj_res quorumkit_lean_ring_packet(lean_obj_arg route, uint64_t owner, uint64_t slot, uint64_t ballot,
                                        lean_obj_arg passed);
uint8_t quorumkit_lean_ring_valid(uint64_t size, lean_obj_arg route);
uint8_t quorumkit_lean_ring_prepare(uint64_t size, uint64_t peer, uint64_t sender, uint64_t promised,
                                    lean_obj_arg route);
uint8_t quorumkit_lean_ring_advance(uint64_t size, uint64_t peer, uint64_t sender, uint64_t previous,
                                    uint8_t same_value, lean_obj_arg pinned, lean_obj_arg packet);
uint8_t quorumkit_lean_ring_complete(uint64_t size, uint64_t peer, lean_obj_arg packet);
uint8_t quorumkit_lean_ring_notice(uint64_t size, uint64_t peer, uint64_t sender, lean_obj_arg packet);

static bool fits(quorumkit_paxos_ring_route route) {
  return route.size > 0 && route.size <= 64 && route.path.peers && route.path.count <= route.size;
}

static bool packet_fits(quorumkit_paxos_ring_packet packet) {
  return fits(packet.route) && packet.passed.count <= packet.route.size &&
         (packet.passed.count == 0 || packet.passed.peers);
}

static lean_obj_res copy_path(quorumkit_paxos_ring_path path) {
  lean_object* bytes = lean_alloc_sarray(1, path.count, path.count);
  if (path.count != 0) {
    memcpy(lean_sarray_cptr(bytes), path.peers, path.count);
  }
  return bytes;
}

static lean_obj_res copy_route(quorumkit_paxos_ring_route route) {
  return quorumkit_lean_ring_route(route.size, route.ballot, copy_path(route.path));
}

static lean_obj_res copy_packet(quorumkit_paxos_ring_packet packet) {
  return quorumkit_lean_ring_packet(copy_route(packet.route), packet.owner, packet.slot, packet.ballot,
                                    copy_path(packet.passed));
}

bool quorumkit_paxos_ring_valid(quorumkit_paxos_ring_route route) {
  return fits(route) && quorumkit_initialize() && quorumkit_lean_ring_valid(route.size, copy_route(route));
}

bool quorumkit_paxos_ring_prepare(quorumkit_paxos_ring_route route, uint64_t peer, uint64_t sender, uint64_t promised) {
  return fits(route) && quorumkit_initialize() &&
         quorumkit_lean_ring_prepare(route.size, peer, sender, promised, copy_route(route));
}

bool quorumkit_paxos_ring_select(quorumkit_paxos_ring_route route, const quorumkit_paxos_promise* replies, size_t count,
                                 uint64_t* source) {
  if (!replies || !source || !quorumkit_paxos_ring_valid(route)) {
    return false;
  }

  // The first majority on the path must give every reply in this
  // prepare. The ordinary proposer then selects the command to send.
  const size_t voters = route.size / 2 + 1;
  if (count != voters) {
    return false;
  }
  for (size_t i = 0; i < voters; ++i) {
    if (replies[i].peer != route.path.peers[i]) {
      return false;
    }
  }

  const quorumkit_paxos_configuration group = {route.size, voters, voters};
  return quorumkit_paxos_select(group, route.ballot, replies, count, source);
}

bool quorumkit_paxos_ring_advance(quorumkit_paxos_ring_route pinned, uint64_t peer, uint64_t sender,
                                  quorumkit_paxos_ring_packet packet, uint64_t previous, bool same_value) {
  if (!fits(pinned) || !packet_fits(packet) || pinned.size != packet.route.size || previous > pinned.ballot) {
    return false;
  }

  return quorumkit_initialize() && quorumkit_lean_ring_advance(pinned.size, peer, sender, previous, same_value,
                                                               copy_route(pinned), copy_packet(packet));
}

bool quorumkit_paxos_ring_complete(quorumkit_paxos_ring_packet packet, uint64_t peer) {
  return packet_fits(packet) && quorumkit_initialize() &&
         quorumkit_lean_ring_complete(packet.route.size, peer, copy_packet(packet));
}

bool quorumkit_paxos_ring_notice(quorumkit_paxos_ring_packet packet, uint64_t peer, uint64_t sender) {
  return packet_fits(packet) && quorumkit_initialize() &&
         quorumkit_lean_ring_notice(packet.route.size, peer, sender, copy_packet(packet));
}
