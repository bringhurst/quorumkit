#include <time.h>

#include <chrono>
#include <exception>

#include "live_internal.hpp"

namespace quorumkit::braft {

namespace detail {

TimeMs LiveNow() {
  // Include time spent in system suspend without using the wall clock.
#if defined(__APPLE__)
  constexpr auto kClock = CLOCK_MONOTONIC_RAW;
#elif defined(CLOCK_BOOTTIME)
  constexpr auto kClock = CLOCK_BOOTTIME;
#else
  constexpr auto kClock = CLOCK_MONOTONIC;
#endif

  timespec time;
  if (clock_gettime(kClock, &time) != 0) {
    std::terminate();
  }

  return static_cast<TimeMs>(time.tv_sec) * 1000 + static_cast<TimeMs>(time.tv_nsec) / 1'000'000;
}

LiveWorker::LiveWorker() : thread_([this] { Run(); }) {}

LiveWorker::~LiveWorker() {
  {
    std::scoped_lock lock(mutex_);
    stopping_ = true;
  }

  ready_.notify_one();
  thread_.join();
}

void LiveWorker::Post(std::function<void()> task, TimeMs due) {
  {
    std::scoped_lock lock(mutex_);
    jobs_.emplace(due, std::move(task));
  }

  ready_.notify_one();
}

void LiveWorker::Run() {
  std::unique_lock lock(mutex_);
  while (!stopping_) {
    if (jobs_.empty()) {
      ready_.wait(lock);
      continue;
    }

    const auto now = LiveNow();
    const auto first = jobs_.begin();
    if (first->first > now) {
      ready_.wait_for(lock, std::chrono::milliseconds(first->first - now));
      continue;
    }

    auto task = std::move(first->second);
    jobs_.erase(first);

    // Both the callback and the destructors of its captures can post work
    // to this queue. Release the captures before taking the lock again.
    lock.unlock();
    task();
    task = {};
    lock.lock();
  }
}

}  // namespace detail

LiveRuntime::LiveRuntime(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
LiveRuntime::~LiveRuntime() = default;

std::shared_ptr<LiveRuntime> LiveRuntime::Start(Options options, std::error_code& ec) {
  if (!options.authorize || options.replica_workers == 0 || options.snapshot_workers == 0 ||
      (options.server && (!options.listen.empty() || options.rpc_threads != 0))) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  auto impl = std::make_unique<Impl>();
  impl->authenticator = std::move(options.client_authenticator);
  impl->resolve_peer = std::move(options.resolve_peer);
  impl->outbound_family = options.outbound_family;
  impl->cli_enabled = static_cast<bool>(options.authorize_cli);

  try {
    for (std::size_t i = 0; i < options.replica_workers; ++i) {
      impl->replicas.push_back(std::make_unique<detail::LiveWorker>());
    }

    for (std::size_t i = 0; i < options.snapshot_workers; ++i) {
      impl->downloads.push_back(std::make_unique<detail::LiveWorker>());
    }

    for (std::size_t i = 0; i < options.append_workers; ++i) {
      impl->appends.push_back(std::make_unique<detail::LiveWorker>());
    }
  } catch (const std::system_error& error) {
    ec = error.code();
    return {};
  }

  if (options.server) {
    impl->endpoint =
        RpcEndpoint::Attach(*options.server, std::move(options.authorize), ec, std::move(options.authorize_cli));
  } else {
    impl->endpoint = RpcEndpoint::Listen(std::move(options.listen), options.rpc_threads, std::move(options.authorize),
                                         ec, std::move(options.authorize_cli));
  }

  if (!impl->endpoint) {
    return {};
  }

  return std::shared_ptr<LiveRuntime>(new LiveRuntime(std::move(impl)));
}

std::string LiveRuntime::Address() const { return impl_->endpoint->Address(); }

bool LiveRuntime::CliEnabled() const { return impl_->cli_enabled; }

std::error_code LiveRuntime::ExportSnapshot(const PublishedSnapshot& snapshot, std::string_view address,
                                            SnapshotExport& offer,
                                            std::shared_ptr<const SnapshotRateLimit> rate_limit) {
  return impl_->endpoint->Export(snapshot, address, offer, std::move(rate_limit));
}

std::error_code LiveRuntime::ExportSnapshot(const SnapshotManifest& manifest, SnapshotFiles::OpenPayload open,
                                            std::string_view address, SnapshotExport& offer,
                                            std::shared_ptr<const SnapshotRateLimit> rate_limit) {
  return impl_->endpoint->Export(manifest, std::move(open), address, offer, std::move(rate_limit));
}

}  // namespace quorumkit::braft
