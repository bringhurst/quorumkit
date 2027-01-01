#pragma once

#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace registry {

// All three hosts get the same commands and reply after local application.
// The first voter is the front desk. Every other office checks the same log.
class Trial {
 public:
  using Clock = std::chrono::steady_clock;
  using Submit = std::function<void(uint64_t term, std::size_t first, std::size_t count)>;

  Trial(std::size_t voters, std::size_t bytes, std::size_t burst, std::size_t read_every, std::size_t interval_ms);
  ~Trial();

  [[nodiscard]] std::size_t Voters() const { return offices_.size(); }
  [[nodiscard]] std::filesystem::path Directory(std::size_t voter) const;
  [[nodiscard]] const std::string& Command(std::size_t request) const { return commands_.at(request); }

  void Leader(std::size_t voter, uint64_t term);
  void Apply(std::size_t voter, uint64_t index, std::string_view command);
  void Reject();

  // The native driver exposes two more points on the leader's worker.
  void Start(std::size_t request) { calls_[request].started = Clock::now(); }
  void Saved(std::size_t request) { calls_[request].saved = Clock::now(); }

  void Run(const Submit& submit);
  void Report() const;

 private:
  struct Office {
    std::size_t applied = 0;
    std::size_t last_write = 0;
  };

  struct Call {
    Clock::time_point arrival;
    Clock::time_point started;
    Clock::time_point saved;
    Clock::time_point reply;
  };

  void Wait(const std::function<bool()>& ready);

  static constexpr std::size_t kRequests = 64;
  const std::size_t burst_;
  const std::chrono::milliseconds interval_;
  std::filesystem::path root_;
  std::vector<Office> offices_;
  std::vector<std::string> commands_;
  std::vector<std::size_t> expected_;
  std::vector<Call> calls_;

  std::mutex mutex_;
  std::condition_variable changed_;
  double cpu_seconds_ = 0;
  uint64_t term_ = 0;
  std::size_t rejected_ = 0;
  bool failed_ = false;
};

// Link one host per executable. Stock braft and the Node shim export the
// same symbols and must never appear on the same link line.
void Serve(Trial& trial, bool batch);

}  // namespace registry
