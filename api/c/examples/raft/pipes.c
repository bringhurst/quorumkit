#define _POSIX_C_SOURCE 200809L

#include "pipes.h"

#include <limits.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

// How does B know who sent a packet? The launcher writes the sender's
// name on B's private input pipe. Each voter writes only a destination.
// See api/python/examples/cluster.py for the other end of the pipes.
enum { kHeader = 14, kLimit = 1024 * 1024 };

uint64_t shop_now(void) {
  struct timespec now;
  if (clock_gettime(CLOCK_MONOTONIC, &now)) {
    abort();
  }

  return (uint64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

bool shop_send(char kind, char peer, uint64_t call, quorumkit_raft_bytes data) {
  if (data.size > kLimit) {
    return false;
  }

  uint8_t header[kHeader] = {kind, peer};
  for (int i = 0; i < 8; ++i) {
    header[9 - i] = call >> (8 * i);
  }
  for (int i = 0; i < 4; ++i) {
    header[13 - i] = data.size >> (8 * i);
  }

  return fwrite(header, 1, kHeader, stdout) == kHeader &&
         (!data.size || fwrite(data.data, 1, data.size, stdout) == data.size) && fflush(stdout) == 0;
}

bool shop_report(const char* local, quorumkit_raft_bytes name) { return shop_send('D', local[0], 0, name); }

// Read exactly one frame. Reading ahead into a stdio buffer could leave
// poll waiting on an empty pipe with another request already in memory.
bool shop_read(void* buffer, size_t size) {
  uint8_t* data = buffer;
  while (size) {
    const ssize_t count = read(STDIN_FILENO, data, size);
    if (count <= 0) {
      return false;
    }

    data += count;
    size -= count;
  }

  return true;
}

static uint64_t Number(const uint8_t* data, size_t size) {
  uint64_t value = 0;
  for (size_t i = 0; i < size; ++i) {
    value = (value << 8) | data[i];
  }

  return value;
}

shop_input shop_poll(uint64_t wait_ms, shop_frame* frame) {
  struct pollfd input = {.fd = STDIN_FILENO, .events = POLLIN};
  const int ready = wait_ms ? poll(&input, 1, wait_ms > INT_MAX ? INT_MAX : (int)wait_ms) : 0;
  if (ready == 0) {
    return SHOP_TIMER;
  }

  uint8_t header[kHeader];
  if (ready < 0 || !shop_read(header, sizeof(header))) {
    return SHOP_ERROR;
  }

  const char sender = (char)header[1];
  const uint64_t call = Number(header + 2, 8);
  const size_t size = Number(header + 10, 4);
  if (header[0] == 'S' && sender == '-' && !call && !size) {
    return SHOP_END;
  }

  if (size > kLimit || sender < 'a' || sender > 'c' || !call || (header[0] != 'Q' && header[0] != 'R')) {
    return SHOP_ERROR;
  }

  *frame = (shop_frame){{sender, 0}, call, size};
  return header[0] == 'Q' ? SHOP_REQUEST : SHOP_REPLY;
}

static bool Receive(shop_pipes* pipes, quorumkit_raft_peer* peer, shop_input kind, shop_frame frame) {
  uint8_t* data = malloc(frame.size ? frame.size : 1);
  if (!data || !shop_read(data, frame.size)) {
    free(data);
    return false;
  }

  const quorumkit_raft_bytes packet = {data, frame.size};
  quorumkit_raft_peer_result result;
  if (kind == SHOP_REQUEST) {
    pipes->sender = frame.sender[0];
    pipes->call = frame.call;
    result = quorumkit_raft_peer_receive(peer, shop_now(), frame.sender, packet, &pipes->reply);
  } else {
    const quorumkit_raft_ticket ticket = {pipes->instance, frame.call};
    result = quorumkit_raft_peer_complete(peer, shop_now(), frame.sender, ticket, packet);
  }

  free(data);
  return result == QUORUMKIT_RAFT_PEER_OK;
}

shop_event shop_wait(shop_pipes* pipes, quorumkit_raft_peer* peer) {
  const shop_event failed = {.kind = SHOP_FAILED};

  for (;;) {
    quorumkit_raft_effect effect;
    quorumkit_raft_peer_result result;
    while ((result = quorumkit_raft_peer_next(peer, &effect)) == QUORUMKIT_RAFT_PEER_OK) {
      if (effect.kind == QUORUMKIT_RAFT_APPLY) {
        pipes->offered = true;
        return (shop_event){.kind = SHOP_APPLY, .command = effect.bytes};
      }

      if (effect.kind != QUORUMKIT_RAFT_SEND ||
          !shop_send('Q', effect.destination[0], effect.ticket.number, effect.bytes)) {
        return failed;
      }

      pipes->instance = effect.ticket.instance;
    }

    if (result != QUORUMKIT_RAFT_PEER_EMPTY) {
      return failed;
    }

    if (pipes->call) {
      if (!shop_send('R', pipes->sender, pipes->call, pipes->reply)) {
        return failed;
      }

      pipes->call = 0;
    }

    quorumkit_raft_peer_view view;
    if (quorumkit_raft_peer_inspect(peer, &view) != QUORUMKIT_RAFT_PEER_OK) {
      return failed;
    }

    if (view.leader_ready && !pipes->offered) {
      pipes->offered = true;
      return (shop_event){.kind = SHOP_LEADER, .term = view.term};
    }

    shop_frame frame;
    const uint64_t now = shop_now();
    const shop_input kind = shop_poll(view.deadline_ms > now ? view.deadline_ms - now : 0, &frame);
    if (kind == SHOP_END) {
      return (shop_event){.kind = SHOP_STOP};
    }

    if (kind == SHOP_TIMER) {
      if (quorumkit_raft_peer_tick(peer, shop_now()) != QUORUMKIT_RAFT_PEER_OK) {
        return failed;
      }
    } else if (kind == SHOP_ERROR || !Receive(pipes, peer, kind, frame)) {
      return failed;
    }
  }
}
