// What does Alice wait for between joining the queue and getting a reply?
#include "trial.hpp"

#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <ctime>
#include <iostream>
#include <stdexcept>
#include <system_error>
#include <thread>

namespace registry {

Trial::Trial(std::size_t voters, std::size_t bytes, std::size_t burst, std::size_t read_every, std::size_t interval_ms)
    : burst_(burst), interval_(interval_ms), calls_(kRequests + 1) {
  if (voters > 5 || voters % 2 == 0 || bytes < 32 || bytes > 65536 || !burst || kRequests % burst != 0 ||
      read_every > kRequests || interval_ms > 1000) {
    throw std::invalid_argument("use 1, 3 or 5 voters, 32 to 65536 bytes, a divisor of 64, 0 to 64 and 0 to 1000 ms");
  }

  offices_.resize(voters);

  // Request zero warms the connections and saves the first name. A read
  // goes through the log on every host. It returns the last edit number.
  std::size_t last = 0;
  for (std::size_t i = 0; i <= kRequests; ++i) {
    const bool read = i && read_every && i % read_every == 0;
    auto command = std::string(read ? "read " : "edit ") + std::to_string(i) + " 1042";
    if (!read) {
      last = i;
      command += i ? " Steve" : " Dave";
    }

    command.resize(bytes, ' ');
    commands_.push_back(std::move(command));
    expected_.push_back(last);
  }

  auto path = (std::filesystem::temp_directory_path() / "quorumkit-offices.XXXXXX").string();
  if (!mkdtemp(path.data())) {
    throw std::system_error(errno, std::generic_category());
  }

  root_ = path;
}

Trial::~Trial() {
  std::error_code ignored;
  std::filesystem::remove_all(root_, ignored);
}

std::filesystem::path Trial::Directory(std::size_t voter) const {
  const auto path = root_ / std::to_string(voter);
  std::filesystem::create_directory(path);
  for (const auto* store : {"log", "raft_meta", "snapshot"}) {
    std::filesystem::create_directory(path / store);
  }

  return path;
}

void Trial::Leader(std::size_t voter, uint64_t term) {
  std::scoped_lock lock(mutex_);
  if (voter != 0 || !term || (term_ && term_ != term)) {
    failed_ = true;
  } else if (term_) {
    return;
  } else {
    // The sender reads this after Wait. It stays fixed for the run.
    term_ = term;
  }

  changed_.notify_one();
}

void Trial::Reject() {
  std::scoped_lock lock(mutex_);
  ++rejected_;
  changed_.notify_one();
}

void Trial::Apply(std::size_t voter, uint64_t index, std::string_view command) {
  std::scoped_lock lock(mutex_);
  auto& office = offices_[voter];
  const auto i = office.applied;

  // The opening entry occupies index one. Check the command bytes as
  // well as the index, including the padding in larger requests.
  if (i >= commands_.size() || index != i + 2 || command != commands_[i]) {
    failed_ = true;
  } else {
    if (command.starts_with("edit ")) {
      office.last_write = i;
    }

    if (office.last_write != expected_[i]) {
      failed_ = true;
    }

    ++office.applied;
    if (voter == 0) {
      calls_[i].reply = Clock::now();
    }
  }

  changed_.notify_one();
}

void Trial::Wait(const std::function<bool()>& ready) {
  std::unique_lock lock(mutex_);
  const auto done = changed_.wait_for(lock, std::chrono::seconds(10), [&] { return failed_ || rejected_ || ready(); });
  if (!done || failed_ || rejected_) {
    std::cerr << "applied_including_warmup=" << offices_[0].applied << " rejected=" << rejected_
              << " timeouts=" << !done << '\n';
    throw std::runtime_error("leadership, application or delivery failed");
  }
}

void Trial::Run(const Submit& submit) {
  Wait([&] { return term_ != 0; });
  submit(term_, 0, 1);

  const auto caught_up = [&] {
    return std::ranges::all_of(offices_, [&](auto& o) { return o.applied == offices_[0].applied; });
  };
  Wait([&] { return offices_[0].applied == 1 && caught_up(); });

  // With an arrival interval, charge delays behind the previous burst
  // to the waiting callers. With zero, send as soon as the window drains.
  const auto cpu = std::clock();
  const auto start = Clock::now();
  for (std::size_t first = 1; first <= kRequests; first += burst_) {
    auto arrival = Clock::now();
    if (interval_.count()) {
      arrival = start + interval_ * ((first - 1) / burst_);
      std::this_thread::sleep_until(arrival);
    }

    for (std::size_t i = first; i < first + burst_; ++i) {
      calls_[i].arrival = arrival;
    }

    submit(term_, first, burst_);
    Wait([&] { return offices_[0].applied == first + burst_; });
  }

  cpu_seconds_ = static_cast<double>(std::clock() - cpu) / CLOCKS_PER_SEC;
  Wait(caught_up);
}

void Trial::Report() const {
  // All voters have joined. Include any errors from the final callbacks.
  if (failed_ || rejected_) {
    throw std::runtime_error("late failure while stopping the group");
  }

  const auto micros = [](auto duration) { return std::chrono::duration<double, std::micro>(duration).count(); };
  std::vector<double> latency;
  double queue = 0, save = 0, commit = 0;
  for (std::size_t i = 1; i <= kRequests; ++i) {
    const auto& call = calls_[i];
    latency.push_back(micros(call.reply - call.arrival));
    if (call.started != Clock::time_point{}) {
      if (call.started < call.arrival || call.saved < call.started || call.reply < call.saved) {
        throw std::runtime_error("wrong submission, save or reply order");
      }

      queue += micros(call.started - call.arrival);
      save += micros(call.saved - call.started);
      commit += micros(call.reply - call.saved);
    }
  }

  std::ranges::sort(latency);
  const auto percentile = [&](std::size_t p) { return latency[(p * kRequests + 99) / 100 - 1]; };
  const auto elapsed = micros(calls_.back().reply - calls_[1].arrival);
  std::cout << "completed=" << kRequests << " rejected=0 timeouts=0 elapsed_us=" << elapsed
            << " cpu_us=" << cpu_seconds_ * 1e6 << " calls_per_s=" << kRequests * 1e6 / elapsed
            << " p50_us=" << percentile(50) << " p95_us=" << percentile(95) << " p99_us=" << percentile(99);
  if (calls_[1].started != Clock::time_point{}) {
    std::cout << " queue_us=" << queue / kRequests << " save_us=" << save / kRequests
              << " commit_apply_us=" << commit / kRequests;
  }

  std::cout << '\n';
}

}  // namespace registry

int main(int argc, char** argv) try {
  const bool batch = argc == 7 && std::string_view(argv[6]) == "--batch";
  if (argc != 6 && !batch) {
    throw std::invalid_argument("pass voters, bytes, burst size, read every N and burst interval in ms");
  }

  const auto number = [](std::string_view text) {
    std::size_t value;
    const auto end = text.data() + text.size();
    const auto parsed = std::from_chars(text.data(), end, value);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
      throw std::invalid_argument("expected an unsigned decimal number");
    }

    return value;
  };

  registry::Trial trial(number(argv[1]), number(argv[2]), number(argv[3]), number(argv[4]), number(argv[5]));
  registry::Serve(trial, batch);
  trial.Report();
  return 0;
} catch (const std::exception& error) {
  std::cerr << error.what() << '\n';
  return 1;
}
