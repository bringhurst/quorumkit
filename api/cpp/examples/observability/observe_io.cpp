#include <opentelemetry/sdk/metrics/meter_provider.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <future>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "checkout_metrics.hpp"
#include "host_metrics.hpp"
#include "quorumkit/abd/register.hpp"
#include "quorumkit/paxos/driver.hpp"
#include "reader.hpp"

namespace {

namespace abd = quorumkit::abd;
namespace paxos = quorumkit::paxos;
using namespace std::chrono_literals;
using shop::HostSamples;

// B loses its reply after saving a vote. How many votes reach the
// journal when A asks again? Expect one save and two replies from B.
// See Paxos Made Simple, section 2.5.
void Check(bool ok) {
  if (!ok) {
    throw std::runtime_error("Unexpected packet, save or receipt");
  }
}

// Keep a private record of the run to compare with observation off.
// Only the counts, sizes and elapsed times leave the driver thread.
enum class Event { kQueued, kDropped, kSave };
using History = std::vector<std::pair<Event, std::string>>;

struct Shop {
  HostSamples* samples;
  History history{};
  HostSamples::Clock::time_point now{};

  template <class Step>
  std::string Send(const Step& step, uint64_t to, bool queued = true) {
    Check(step.outgoing.size() == 1 && step.outgoing.front().to == to);
    const auto& bytes = step.outgoing.front().bytes;
    history.emplace_back(queued ? Event::kQueued : Event::kDropped, bytes);

    if (samples) {
      samples->Packet(bytes.size(), queued);
    }

    return bytes;
  }

  template <class Write>
  void Save(const std::string& bytes, Write write) {
    history.emplace_back(Event::kSave, bytes);

    auto sync = [&] {
      now += 125ms;
      write();
    };

    if (samples) {
      samples->Save(bytes.size(), sync, [&] { return now; });
    } else {
      sync();
    }
  }
};

class LostReply final : public std::runtime_error {
 public:
  LostReply() : std::runtime_error("Lost disk reply") {}
};

class Door final : public abd::Store {
 public:
  explicit Door(Shop& shop, bool lose = false) : shop_(shop), lose_(lose) {}

  std::optional<abd::Image> Load() override { return saved_; }

  void Save(abd::Image image) override {
    shop_.Save(image.bytes, [&] {
      saved_ = std::move(image);
      if (lose_ && saved_->generation == 2) {
        throw LostReply();
      }
    });
  }

 private:
  Shop& shop_;
  bool lose_;
  std::optional<abd::Image> saved_;
};

// First lose the packet. Then B saves Steve and the disk reports an
// error. Reopen B and retry the original copy one more time.
History Sign(HostSamples* samples, int losses) {
  Shop shop{samples};
  Door first(shop);
  Door second(shop, true);
  const abd::Options options{"sign", 1, 2, 0, "Gale"};
  auto a = abd::Register::Create({"sign", 0, 2, 0, "Gale"}, first);

  {
    auto b = abd::Register::Create(options, second);
    const auto sale = a.BeginWrite("Steve");
    const auto copy = shop.Send(sale, 1, false);

    for (int i = 1; i < losses; ++i) {
      Check(shop.Send(a.Retry(), 1, false) == copy);
    }

    try {
      (void)b.Receive(0, shop.Send(a.Retry(), 1));
      throw std::runtime_error("B answered after a failed save");
    } catch (const LostReply&) {
      Check(a.GetStatus().pending == sale.started);
    }
  }

  auto back = abd::Register::Reopen(options, second);
  const auto ack = back.Receive(0, shop.Send(a.Retry(), 1));
  const auto answer = a.Receive(1, shop.Send(ack, 0));
  const auto receipt = std::get<abd::WriteReceipt>(answer.completed.value());

  Check(receipt.request == abd::Request{0, 1} && receipt.tag == abd::Tag{1, 0});
  Check(!a.GetStatus().pending && back.GetStatus().local == receipt.tag);

  return std::move(shop.history);
}

class Notebook final : public paxos::Journal {
 public:
  explicit Notebook(Shop& shop) : shop_(shop) {}

  std::optional<Contents> Load() override { return disk_.Load(); }

  void Save(Update update) override {
    shop_.Save(update.data, [&] { disk_.Save(std::move(update)); });
  }

 private:
  Shop& shop_;
  paxos::MemoryJournal disk_;
};

struct Tills {
  Shop host;
  Notebook first{host};
  Notebook second{host};
  paxos::Driver a = paxos::Driver::Create({"till", 0, {2, 2, 2}}, first);
  paxos::Driver b = paxos::Driver::Create({"till", 1, {2, 2, 2}}, second);

  explicit Tills(HostSamples* samples) : host{samples} {
    const auto promise = b.Receive(0, host.Send(a.Prepare(), 1));
    Check(a.Receive(1, host.Send(promise, 0)).outgoing.empty());
  }

  // Lose the first vote reply. Ask for the same order again after a quarter second.
  std::string Finish(const paxos::Step& attempt, paxos::Slot slot, const std::string& order) {
    const auto vote = b.Receive(0, host.Send(attempt, 1));
    const auto lost = host.Send(vote, 0, false);
    host.now += 250ms;

    const auto again = b.Receive(0, host.Send(a.Retry(), 1));
    const auto reply = host.Send(again, 0);
    Check(lost == reply && second.Load().value().cursor.sequence == 3);

    const auto decision = a.Receive(1, reply);
    const auto heard = b.Receive(0, host.Send(decision, 1));
    Check(a.Receive(1, host.Send(heard, 0)).outgoing.empty());

    for (const auto* step : {&decision, &heard}) {
      Check(step->ready.size() == 1 && step->ready.front().slot == slot && step->ready.front().command == order);
    }

    Check(a.GetStatus().delivered == 1 && b.GetStatus().delivered == 1);
    return decision.ready.front().command.value();
  }
};

History Till(HostSamples* samples) {
  Tills tills(samples);
  const auto sale = tills.a.Submit("Steve");
  tills.Finish(sale, sale.submitted, "Steve");

  return std::move(tills.host.history);
}

void Export(const std::string& rows, const char* prediction) {
  if (prediction) {
    shop::Reader::Check(prediction, rows);
  } else {
    std::cout << rows;
  }
}

// The Java till encodes Alice's ticket in 21 bytes. Give this till a
// request of the same size. Start counting after the prepare. Lose A's
// first offer too. How much of Alice's second is left for the printer?
void SlowOrder(const char* prediction) {
  auto reader = std::make_shared<shop::Reader>();
  shop::sdk::MeterProvider provider;
  provider.AddMetricReader(reader);
  auto meter = provider.GetMeter("org.quorumkit.registry");

  HostSamples samples(HostSamples::Protocol::kPaxos);
  Tills tills(nullptr);
  tills.host.samples = &samples;
  shop::CheckoutMetrics calls(*meter, [&] { return tills.host.now; });
  const std::string order = "Alice's ticket: Steve";
  const auto deadline = tills.host.now + 1s;

  const auto answer = calls.Measure(shop::Call::kPaxosSubmit, [&]() -> shop::Answer<std::string> {
    const auto sale = tills.a.Submit(order);
    const auto dropped = tills.host.Send(sale, 1, false);
    tills.host.now += 250ms;

    const auto retry = tills.a.Retry();
    Check(retry.outgoing.at(0).bytes == dropped);
    return tills.Finish(retry, sale.submitted, order);
  });
  Check(std::get<std::string>(answer) == order && deadline - tills.host.now == 250ms);

  std::async(std::launch::async, [&] {
    shop::HostMetrics reporter(*meter);
    reporter.Record(samples);
    Export(reader->CollectRows(), prediction);
  }).get();
}

void Run(const char* first, const char* stalled) {
  auto reader = std::make_shared<shop::Reader>();
  shop::sdk::MeterProvider provider;
  provider.AddMetricReader(reader);
  auto meter = provider.GetMeter("org.quorumkit.registry");
  shop::HostMetrics reporter(*meter);

  HostSamples sign(HostSamples::Protocol::kAbd);
  HostSamples till(HostSamples::Protocol::kPaxos);
  Check(Sign(&sign, 1) == Sign(nullptr, 1));
  Check(Till(&till) == Till(nullptr));

  // Hold the exporter at the first batch. Each owner has room for
  // sixteen more samples. The sign will lose eight. Both voters must
  // still deliver Steve.
  HostSamples doors(HostSamples::Protocol::kAbd);
  HostSamples orders(HostSamples::Protocol::kPaxos);
  std::promise<void> exporting;
  std::promise<void> resume;

  auto worker = std::async(std::launch::async, [&, sign, till] {
    std::string rows;
    try {
      reporter.Record(sign);
      reporter.Record(till);
      rows = reader->CollectRows();
    } catch (...) {
      exporting.set_exception(std::current_exception());
      return;
    }

    exporting.set_value();
    resume.get_future().get();
    Export(rows, first);

    reporter.Record(doors);
    reporter.Record(orders);
    Export(reader->CollectRows(), stalled);
  });

  exporting.get_future().get();
  try {
    Check(Sign(&doors, 17) == Sign(nullptr, 17));
    Check(Till(&orders) == Till(nullptr));
  } catch (...) {
    resume.set_exception(std::current_exception());
    throw;
  }

  resume.set_value();
  worker.get();
}

}  // namespace

int main(int argc, char** argv) {
  try {
    if (argc == 2) {
      SlowOrder(argv[1]);
    } else {
      Run(argc == 3 ? argv[1] : nullptr, argc == 3 ? argv[2] : nullptr);
    }
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
