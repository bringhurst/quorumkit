#include "quorumkit/abd/simulation.h"

#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "../instance.hpp"
#include "../simulation/network.hpp"
#include "quorumkit/abd/register.hpp"

// A crashes with Steve on its disk. Who will finish the write? Let Bob
// read through A and B after A restarts. Only the register knows which
// pair to copy and when Bob can take it home. See ABD, section 4.
namespace abd = quorumkit::abd;
using abd::Peer;

namespace {

bool Valid(quorumkit_abd_bytes value) { return value.size <= abd::kMaxValue && (!value.size || value.data); }

std::string Copy(quorumkit_abd_bytes value) {
  return value.size ? std::string(reinterpret_cast<const char*>(value.data), value.size) : std::string{};
}

class Disk final : public abd::Store {
 public:
  std::optional<abd::Image> Load() override { return image_; }

  void Save(abd::Image image) override {
    if (image.generation != (image_ ? image_->generation + 1 : 1)) {
      throw std::logic_error("Unexpected register generation");
    }

    image_ = std::move(image);
  }

 private:
  std::optional<abd::Image> image_;
};

struct Door {
  Disk disk;
  std::optional<abd::Register> driver;
  std::optional<abd::Request> current;
  std::optional<std::variant<abd::ReadResult, abd::WriteReceipt>> answer;
};

struct Delivery {
  Peer sender;
  abd::Packet packet;
};

}  // namespace

struct quorumkit_abd_simulation {
  const uint64_t group = quorumkit::NewInstance();
  const std::optional<Peer> writer;
  const std::string initial;
  std::vector<Door> doors;
  quorumkit::simulation::Network<Delivery> network;
  size_t queued = 0;
  uint64_t now = 0;
  bool stopped = false;

  quorumkit_abd_simulation(size_t size, std::optional<Peer> writer, std::string initial, uint64_t seed)
      : writer(writer), initial(std::move(initial)), doors(size), network(seed) {
    for (Peer peer = 0; peer < size; ++peer) {
      auto& door = doors[peer];
      door.driver.emplace(abd::Register::Create(Options(peer), door.disk));
    }
  }

  abd::Options Options(Peer peer) const { return {"sign", peer, doors.size(), writer, initial}; }

  void Record(Peer peer, abd::Step step) {
    auto& door = doors.at(peer);
    if (step.started) {
      door.current = step.started;
      door.answer.reset();
    }

    if (step.completed) {
      const auto id = std::visit([](const auto& done) { return done.request; }, *step.completed);
      if (id != door.current || door.answer) {
        throw std::logic_error("Unexpected register answer");
      }

      door.answer = std::move(step.completed);
    }

    // Repeated crashes can leave any number of old packets in flight.
    // Lose new packets once the network holds 64 MiB of bodies.
    for (auto& packet : step.outgoing) {
      if (queued + packet.bytes.size() <= 64 * 1024 * 1024) {
        queued += packet.bytes.size();
        network.Send(now, {peer, std::move(packet)});
      }
    }
  }

  bool Wait(Peer peer, uint64_t timeout) {
    if (now >= UINT64_MAX - timeout) {
      throw std::overflow_error("Simulation clock exhausted");
    }

    const auto end = now + timeout;
    auto& caller = doors[peer];
    bool retried = false;
    while (!caller.answer) {
      if (network.Next() == UINT64_MAX && !retried) {
        Record(peer, caller.driver->Retry());
        retried = true;
      }

      if (network.Next() > end) {
        now = end;
        return false;
      }

      now = network.Next();
      auto [sender, packet] = network.Take();
      queued -= packet.bytes.size();
      if (auto& target = doors.at(packet.to).driver) {
        Record(packet.to, target->Receive(sender, packet.bytes));
      }
    }

    return true;
  }
};

namespace {

// A refusal leaves the register open. Any other exception can interrupt
// a save or the release of packets. Stop the group at that point.
template <typename Action>
quorumkit_abd_status Run(quorumkit_abd_simulation* sim, Peer peer, Action action) {
  if (!sim || peer >= sim->doors.size()) {
    return QUORUMKIT_ABD_INVALID;
  }
  if (sim->stopped) {
    return QUORUMKIT_ABD_STOPPED;
  }

  try {
    return action(sim->doors[peer]);
  } catch (const abd::Busy&) {
    return QUORUMKIT_ABD_BUSY;
  } catch (const abd::NotWriter&) {
    return QUORUMKIT_ABD_NOT_WRITER;
  } catch (...) {
    sim->stopped = true;
    return QUORUMKIT_ABD_STOPPED;
  }
}

quorumkit_abd_status Begin(quorumkit_abd_simulation* sim, Peer peer, const quorumkit_abd_bytes* value,
                           quorumkit_abd_sim_call* out) {
  return Run(sim, peer, [&](Door& door) {
    if (!out || !door.driver || (value && !Valid(*value))) {
      return QUORUMKIT_ABD_INVALID;
    }

    auto step = value ? door.driver->BeginWrite(Copy(*value)) : door.driver->BeginRead();
    const auto request = step.started.value();
    sim->Record(peer, std::move(step));
    *out = {sim->group, {request.owner, request.sequence}};
    return QUORUMKIT_ABD_OK;
  });
}

}  // namespace

quorumkit_abd_status quorumkit_abd_sim_open(uint64_t peers, Peer writer, quorumkit_abd_bytes initial, uint64_t seed,
                                            quorumkit_abd_simulation** out) {
  if (!out || !peers || peers > 64 || !Valid(initial) || (writer != QUORUMKIT_ABD_ALL_WRITERS && writer >= peers)) {
    return QUORUMKIT_ABD_INVALID;
  }

  try {
    const auto owner = writer == QUORUMKIT_ABD_ALL_WRITERS ? std::nullopt : std::optional(writer);
    *out = new quorumkit_abd_simulation(peers, owner, Copy(initial), seed);
    return QUORUMKIT_ABD_OK;
  } catch (...) {
    return QUORUMKIT_ABD_UNAVAILABLE;
  }
}

void quorumkit_abd_sim_close(quorumkit_abd_simulation* sim) { delete sim; }

quorumkit_abd_status quorumkit_abd_sim_begin_read(quorumkit_abd_simulation* sim, Peer peer,
                                                  quorumkit_abd_sim_call* out) {
  return Begin(sim, peer, nullptr, out);
}

quorumkit_abd_status quorumkit_abd_sim_begin_write(quorumkit_abd_simulation* sim, Peer peer, quorumkit_abd_bytes value,
                                                   quorumkit_abd_sim_call* out) {
  return Begin(sim, peer, &value, out);
}

quorumkit_abd_status quorumkit_abd_sim_wait(quorumkit_abd_simulation* sim, quorumkit_abd_sim_call call,
                                            uint64_t timeout_ms, quorumkit_abd_sim_result* out) {
  const Peer peer = call.request.owner;
  return Run(sim, peer, [&](Door& door) {
    if (!out || !timeout_ms || timeout_ms > 60000 || !door.driver || call.group != sim->group ||
        door.current != abd::Request{peer, call.request.sequence}) {
      return QUORUMKIT_ABD_INVALID;
    }
    if (!sim->Wait(peer, timeout_ms)) {
      return QUORUMKIT_ABD_INCOMPLETE;
    }

    if (const auto* read = std::get_if<abd::ReadResult>(&*door.answer)) {
      *out = {QUORUMKIT_ABD_READ,
              {read->tag.counter, read->tag.writer},
              {reinterpret_cast<const uint8_t*>(read->value.data()), read->value.size()}};
    } else {
      const auto tag = std::get<abd::WriteReceipt>(*door.answer).tag;
      *out = {QUORUMKIT_ABD_WRITTEN, {tag.counter, tag.writer}, {}};
    }
    return QUORUMKIT_ABD_OK;
  });
}

quorumkit_abd_status quorumkit_abd_sim_crash(quorumkit_abd_simulation* sim, Peer peer) {
  return Run(sim, peer, [](Door& door) {
    if (!door.driver) {
      return QUORUMKIT_ABD_INVALID;
    }

    door.driver.reset();
    door.current.reset();
    door.answer.reset();
    return QUORUMKIT_ABD_OK;
  });
}

quorumkit_abd_status quorumkit_abd_sim_restart(quorumkit_abd_simulation* sim, Peer peer) {
  return Run(sim, peer, [&](Door& door) {
    if (door.driver) {
      return QUORUMKIT_ABD_INVALID;
    }

    door.driver.emplace(abd::Register::Reopen(sim->Options(peer), door.disk));
    return QUORUMKIT_ABD_OK;
  });
}
