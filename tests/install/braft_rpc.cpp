#include <cassert>
#include <system_error>

#include "quorumkit/braft/live_replica.hpp"

int main() {
  std::error_code ec;
  auto runtime = quorumkit::braft::LiveRuntime::Start(
      {.listen = "127.0.0.1:0", .authorize = [](auto, const auto&) { return false; }}, ec);
  assert(!ec && runtime);
  assert(runtime->Address().starts_with("127.0.0.1:"));
}
