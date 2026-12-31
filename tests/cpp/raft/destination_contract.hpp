// Every archive store must preserve the first complete object under a key.
#pragma once

#include <cassert>
#include <stdexcept>

#include "destination.hpp"

namespace quorumkit::backup::test {

inline Deadline Wait() { return {Deadline::Clock::now() + std::chrono::seconds(10)}; }

template <class Exception, class Action>
void Refuses(Action action) {
  try {
    action();
    assert(false);
  } catch (const Exception&) {
  }
}

inline void Contract(Destination& destination, const std::string& instance) {
  std::string data(128 * 1024 + 1, '\0');
  data.front() = '7';
  data[65536] = '4';
  data.back() = '1';
  const Key key{instance, "first", 0};
  StoreExact(destination, key, data, Wait());
  StoreExact(destination, key, data, Wait());
  StoreExact(destination, {instance, "first", 1}, "", Wait());
  StoreExact(destination, {instance, "first", {}}, "manifest", Wait());
  StoreExact(destination, {instance, "second", 0}, "9", Wait());

  auto changed = data;
  changed.back() = '2';
  Refuses<std::runtime_error>([&] { StoreExact(destination, key, changed, Wait()); });
  Refuses<std::runtime_error>([&] { StoreExact(destination, key, "short", Wait()); });
  StoreExact(destination, key, data, Wait());

  // A second creator wins while the first streams its private copy.
  const Key concurrent{instance, "race", 2};
  const auto first = destination.Create(
      concurrent, 1,
      [&](auto, std::span<char> bytes) {
        StoreExact(destination, concurrent, "9", Wait());
        bytes.front() = '7';
      },
      Wait());
  assert(first == Creation::kExists);
  StoreExact(destination, concurrent, "9", Wait());

  const Key canceled{instance, "canceled", 0};
  std::stop_source stop;
  Refuses<std::system_error>([&] {
    (void)destination.Create(canceled, 1,
                             [&](auto, std::span<char> bytes) {
                               bytes.front() = '7';
                               stop.request_stop();
                             },
                             {Wait().end, stop.get_token()});
  });
  Refuses<std::system_error>([&] { destination.Open(canceled, 1, [](auto) { assert(false); }, Wait()); });
  Refuses<std::system_error>([&] { StoreExact(destination, canceled, "7", {Deadline::Clock::now()}); });
  StoreExact(destination, canceled, "9", Wait());
}

}  // namespace quorumkit::backup::test
