#include <memory>
#include <vector>

#include "pipes.h"

int main(int argc, char** argv) {
  if (argc != 3) {
    return 1;
  }

  const char* voters[] = {"a", "b", "c"};
  quorumkit_raft_peer* raw;
  if (quorumkit_raft_peer_create("moon", argv[1], argv[2], voters, 3, shop_now(), &raw) != QUORUMKIT_RAFT_PEER_OK) {
    return 1;
  }

  const auto close = &quorumkit_raft_peer_close;
  std::unique_ptr<quorumkit_raft_peer, decltype(close)> peer(raw, close);
  shop_pipes pipes{};
  std::vector<uint8_t> sign;

  for (;;) {
    const auto event = shop_wait(&pipes, peer.get());

    if (event.kind == SHOP_LEADER) {
      const uint8_t name[] = "Steve";
      const quorumkit_raft_bytes order{name, sizeof(name) - 1};
      quorumkit_raft_log_position position;

      if (quorumkit_raft_peer_submit(peer.get(), shop_now(), event.term, order, &position) != QUORUMKIT_RAFT_PEER_OK) {
        return 1;
      }
    } else if (event.kind == SHOP_APPLY) {
      sign.assign(event.command.data, event.command.data + event.command.size);

      if (!shop_report(argv[1], {sign.data(), sign.size()})) {
        return 1;
      }
    } else {
      return event.kind == SHOP_STOP ? 0 : 1;
    }
  }
}
