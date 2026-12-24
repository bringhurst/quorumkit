#include <cassert>
#include <string>

#include "../legacy/state_machine.hpp"

#ifdef QUORUMKIT_BRAFT_ASYNC_CLOSURE
#include <braft/util.h>
#include <bthread/bthread.h>

#include <future>
#include <utility>
#endif

namespace {

#ifdef QUORUMKIT_BRAFT_ASYNC_CLOSURE
class AsyncCompletion final : public braft::Closure {
 public:
  explicit AsyncCompletion(std::promise<bthread_t> done) : done_(std::move(done)) {}

  void Run() override {
    auto done = std::move(done_);
    done.set_value(bthread_self());
  }

 private:
  std::promise<bthread_t> done_;
};

void FinishApplyOnBthread() {
  std::promise<bthread_t> done;
  auto thread = done.get_future();
  AsyncCompletion completion(std::move(done));
  {
    braft::AsyncClosureGuard guard(&completion);
  }

  const auto id = thread.get();
  assert(id != 0 && bthread_join(id, nullptr) == 0);
}
#endif

class Completion final : public braft::Closure {
 public:
  void Run() override { ++calls; }

  int calls = 0;
};

class App final : public braft::StateMachine {
 public:
  enum class Action { kConsume, kFailBeforeNext, kFailAfterNext, kReturnEarly };

  void on_apply(braft::Iterator& entry) override {
    ++applies;
    assert(entry.valid() && entry.index() == 17 && entry.term() == 4 && entry.done() == completion);

    if (action == Action::kReturnEarly) {
      return;
    }

    if (action == Action::kFailBeforeNext || action == Action::kFailAfterNext) {
      if (action == Action::kFailAfterNext) {
        entry.next();
        assert(!entry.valid() && entry.index() == 18);
      }

      const butil::Status error(EIO, "Write failed");
      entry.set_error_and_rollback(1, &error);
      assert(!entry.valid() && entry.index() == 17 && !entry.done());
      return;
    }

    bytes = entry.data().to_string();
    if (auto* done = entry.done()) {
      done->Run();
    }

    entry.next();
    entry.next();
    assert(!entry.valid() && entry.index() == 18 && !entry.done());
  }

  int applies = 0;
  std::string bytes;
  braft::Closure* completion = nullptr;
  Action action = Action::kConsume;
};

}  // namespace

int main() {
#ifdef QUORUMKIT_BRAFT_ASYNC_CLOSURE
  FinishApplyOnBthread();
#endif

  constexpr quorumkit::raft::LogPosition position{.term = 4, .index = 17};
  const std::string data("local\0entry", 11);
  butil::IOBuf input;
  assert(input.append(data) == 0);

  App app;
  Completion done;
  app.completion = &done;
  const auto local = quorumkit::braft::legacy::ApplyOne(app, position, input, &done);
  assert(local.status.ok() && local.gave_closure_to_application);
  assert(app.applies == 1 && app.bytes == data && done.calls == 1);

  app.completion = nullptr;
  const auto remote = quorumkit::braft::legacy::ApplyOne(app, position, input);
  assert(remote.status.ok() && !remote.gave_closure_to_application);
  assert(app.applies == 2 && done.calls == 1);

  for (const auto action : {App::Action::kFailBeforeNext, App::Action::kFailAfterNext, App::Action::kReturnEarly}) {
    app.action = action;
    const auto error = quorumkit::braft::legacy::ApplyOne(app, position, input).status;
    assert(error.error_code() == braft::ESTATEMACHINE);
    if (action != App::Action::kReturnEarly) {
      assert(error.error_str() == "Write failed");
    }
  }

  assert(app.applies == 5);
  assert(quorumkit::braft::legacy::ApplyOne(app, {}, input).status.error_code() == EINVAL);
  assert(app.applies == 5);

  app.completion = &done;
  for (const auto action : {App::Action::kFailBeforeNext, App::Action::kFailAfterNext}) {
    app.action = action;
    const auto failed = quorumkit::braft::legacy::ApplyOne(app, position, input, &done);
    assert(failed.status.error_code() == braft::ESTATEMACHINE && !failed.gave_closure_to_application);
    assert(done.calls == 1);
  }

  Completion snapshot;
  app.on_snapshot_save(nullptr, &snapshot);
  assert(snapshot.calls == 1 && snapshot.status().error_code() == ENOSYS);
}
