#include <opentelemetry/sdk/metrics/meter_provider.h>

#include <array>
#include <chrono>
#include <cstdint>
#include <exception>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <stop_token>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "checkout_metrics.hpp"
#include "quorumkit/abd/register.hpp"
#include "quorumkit/paxos/driver.hpp"
#include "quorumkit/raft/simulation.h"
#include "reader.hpp"

namespace {

namespace abd = quorumkit::abd;
namespace paxos = quorumkit::paxos;
using namespace std::chrono_literals;
using registry::Answer;
using registry::Call;
using registry::CheckoutMetrics;
using registry::Failure;

// Alice loses two replies. Did the name change? Did the fee go through?
// Expect two Unknown calls even after we find both results. Each group
// has just one ticket, so both attempts can use the same request bytes.
void Check(bool ok) {
  if (!ok) {
    throw std::runtime_error("Unexpected checkout result");
  }
}

// One ticket per till. Record the first spelling and charge once.
// See Ongaro's dissertation, section 6.3.
struct Till {
  std::optional<std::string> spelling;
  int balance = 100;

  int Charge(std::string_view name) {
    if (!spelling) {
      spelling = name;
      --balance;
    }

    // A retry must refer to the name on the original ticket.
    Check(*spelling == name);
    return balance;
  }
};

class LostReply final : public std::runtime_error {
 public:
  LostReply() : std::runtime_error("Disk reply lost") {}
};

class DoorDisk final : public abd::Store {
 public:
  std::optional<abd::Image> Load() override { return saved_; }

  void Save(abd::Image image) override {
    saved_ = std::move(image);
    if (saved_->generation == 2) {
      throw LostReply();
    }
  }

 private:
  std::optional<abd::Image> saved_;
};

void Sign(const CheckoutMetrics& host) {
  DoorDisk disk;
  const abd::Options options{"sign", 0, 1, 0, "Gale"};

  auto write = [&](abd::Register& door, const char* name) {
    return host.Measure(Call::kAbdWrite, [&]() -> Answer<abd::WriteReceipt> {
      try {
        auto step = door.BeginWrite(name);
        return std::get<abd::WriteReceipt>(step.completed.value());
      } catch (const LostReply&) {
        return Failure::kUnknown;
      }
    });
  };

  auto read = [&](abd::Register& door, std::stop_token stop = {}) {
    return host.Measure(Call::kAbdRead, [&]() -> Answer<std::string> {
      if (stop.stop_requested()) {
        return Failure::kInterrupted;
      }

      auto step = door.BeginRead();
      return std::get<abd::ReadResult>(step.completed.value()).value;
    });
  };

  {
    auto door = abd::Register::Create(options, disk);
    Check(std::get<Failure>(write(door, "Steve")) == Failure::kUnknown);

    try {
      (void)read(door);
      throw std::runtime_error("Stopped door answered a read");
    } catch (const std::logic_error&) {
      // A failed save stops the peer. Reopen it on the same disk.
    }
  }

  auto back = abd::Register::Reopen(options, disk);
  std::stop_source caller;
  caller.request_stop();
  Check(std::get<Failure>(read(back, caller.get_token())) == Failure::kInterrupted);
  Check(std::get<std::string>(read(back)) == "Steve");
  Check(std::get<abd::WriteReceipt>(write(back, "Shirley")).tag.counter == 2);
}

void NorthOffice(const CheckoutMetrics& host) {
  using Group = std::unique_ptr<quorumkit_raft_simulation, decltype(&quorumkit_raft_sim_close)>;
  quorumkit_raft_simulation* group;
  Check(quorumkit_raft_sim_open(3, 42, &group) == QUORUMKIT_RAFT_SIM_OK);
  const Group close(group, quorumkit_raft_sim_close);

  quorumkit_raft_sim_peer leader, other;
  Check(quorumkit_raft_sim_wait_for_leader(group, 5000, &leader) == QUORUMKIT_RAFT_SIM_OK);
  Check(quorumkit_raft_sim_voter(group, (leader.id + 1) % 3, &other) == QUORUMKIT_RAFT_SIM_OK);

  std::array<Till, 3> tills;
  const std::string request = "Steve";

  auto apply = [&](quorumkit_raft_sim_status status, bool submitting) {
    bool matched = false;
    quorumkit_raft_sim_event command;
    quorumkit_raft_sim_result reply;

    while (status == QUORUMKIT_RAFT_SIM_NEEDS_APPLY) {
      Check(quorumkit_raft_sim_pending(group, &command) == QUORUMKIT_RAFT_SIM_OK);
      Check(command.kind == QUORUMKIT_RAFT_SIM_APPLY && command.size == request.size());
      const std::string_view name(reinterpret_cast<const char*>(command.data), command.size);
      Check(name == request);
      tills.at(command.peer.id).Charge(name);

      if (command.submitted) {
        Check(command.peer.id == leader.id && !matched);
        matched = true;
      }
      status = quorumkit_raft_sim_finish(group, command.ticket, &reply);
    }

    if (status == QUORUMKIT_RAFT_SIM_OK) Check(matched == submitting);
    return status;
  };

  auto submit = [&](quorumkit_raft_sim_peer peer, uint64_t wait) {
    return host.Measure(Call::kRaftSubmit, [&]() -> Answer<int> {
      quorumkit_raft_sim_position entry{};
      const auto start = quorumkit_raft_sim_submit(group, peer, reinterpret_cast<const uint8_t*>(request.data()),
                                                   request.size(), wait, &entry);
      const auto status = apply(start, true);

      if (status == QUORUMKIT_RAFT_SIM_NOT_LEADER) {
        return Failure::kRefused;
      }
      if (status == QUORUMKIT_RAFT_SIM_UNKNOWN) {
        return Failure::kUnknown;
      }

      Check(status == QUORUMKIT_RAFT_SIM_OK);
      return tills.at(peer.id).balance;
    });
  };

  Check(std::get<Failure>(submit(other, 5000)) == Failure::kRefused);
  Check(std::get<Failure>(submit(leader, 1)) == Failure::kUnknown);
  Check(tills.at(leader.id).balance == 100);

  // A quorum read lets the late charge finish before Alice comes back.
  auto answer = host.Measure(Call::kRaftRead, [&]() -> Answer<int> {
    Check(apply(quorumkit_raft_sim_read_with_quorum(group, leader, 5000), false) == QUORUMKIT_RAFT_SIM_OK);
    return tills.at(leader.id).balance;
  });
  Check(std::get<int>(answer) == 99);
  Check(std::get<int>(submit(leader, 5000)) == 99);
}

void SouthOffice(const CheckoutMetrics& host) {
  Till till;
  paxos::MemoryJournal disk;
  auto peer = paxos::Driver::Create({"south", 0, {1, 1, 1}}, disk);
  (void)peer.Prepare();

  auto submit = [&](std::chrono::milliseconds left) {
    return host.Measure(Call::kPaxosSubmit, [&]() -> Answer<int> {
      if (left <= 0ms) {
        return Failure::kTimeout;
      }

      const auto step = peer.Submit("Steve");
      const auto& entry = step.ready.at(0);
      Check(entry.slot == step.submitted && entry.command == "Steve");
      return till.Charge(entry.command.value());
    });
  };

  Check(std::get<Failure>(submit(0ms)) == Failure::kTimeout);
  Check(std::get<int>(submit(5s)) == 99);
  Check(std::get<int>(submit(5s)) == 99);

  // A one-voter group applies the marker in this step.
  auto answer = host.Measure(Call::kPaxosRead, [&]() -> Answer<int> {
    const auto read = peer.BeginReadBarrier();
    Check(read.ready.at(0).barrier == read.started_read.value());
    return till.balance;
  });
  Check(std::get<int>(answer) == 99);
}

}  // namespace

int main(int argc, char** argv) {
  try {
    auto reader = std::make_shared<registry::Reader>();
    registry::sdk::MeterProvider provider;
    provider.AddMetricReader(reader);
    auto meter = provider.GetMeter("org.quorumkit.registry");

    // Charge a quarter second per call. The simulation has its own clock.
    CheckoutMetrics::Clock::time_point now;
    CheckoutMetrics host(*meter, [&] { return now += 250ms; });

    Sign(host);
    NorthOffice(host);
    SouthOffice(host);

    if (argc == 2) {
      reader->Check(argv[1]);
    } else {
      std::cout << reader->CollectRows();
    }
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
