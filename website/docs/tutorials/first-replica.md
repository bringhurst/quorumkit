# First replica

[Build the library](../how-to/build-and-test.md) and link your program to
`QuorumKit::QuorumKit`. This example starts a campaign with one voter and checks
that it becomes leader.

```cpp
#include <array>
#include "quorumkit/replica.hpp"

int main() {
  auto replica = quorumkit::Replica::Create({}, {});
  if (!replica) {
    return 1;
  }

  constexpr uint64_t self = 1;
  const std::array voters{self};
  auto status = replica->BeginCampaign({.voters = voters}, self, 100);
  if (!status || status->role != QUORUMKIT_LEADER) {
    return 1;
  }

  return 0;
}
```

The example runs in memory. A deployed host must sync the returned term
and self vote before sending requests or accepting proposals. See the
[library reference](../reference/library.md) for the log and commit calls.
