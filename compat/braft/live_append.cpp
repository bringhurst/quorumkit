// Let another group use this worker while a follower saves AppendEntries.
#include "live_internal.hpp"

namespace quorumkit::braft {

void LiveReplica::Impl::ReceiveAppend(const RpcPacket& packet, RpcReply reply) {
  const auto now = detail::LiveNow();
  raft::AppendWrite write;
  if (auto ec = driver->PrepareAppend(now, packet, write)) {
    reply(ec, {});
    return;
  }

  // Most heartbeats and duplicate requests have no bytes to save.
  if (!write.NeedsStorage()) {
    RpcPacket response;
    const auto ec = driver->CompleteAppend(now, std::move(write).Run(), response);
    reply(ec, std::move(response));
    return;
  }

  // Schedule holds this replica's events, including stop, until the
  // worker gets the result. Only this completion can bypass that queue.
  appending = true;
  auto job = std::make_shared<raft::AppendWrite>(std::move(write));
  appends->Post([weak = weak_from_this(), job = std::move(job), reply = std::move(reply)]() mutable {
    const auto completion = std::move(*job).Run();
    if (auto self = weak.lock()) {
      self->worker.Post([weak, completion, reply = std::move(reply)]() mutable {
        if (auto state = weak.lock()) {
          state->FinishAppend(completion, std::move(reply));
        }
      });
    }
  });
}

void LiveReplica::Impl::FinishAppend(const raft::AppendWrite::Completion& completion, RpcReply reply) {
  RpcPacket response;
  const auto ec = driver->CompleteAppend(detail::LiveNow(), completion, response);
  reply(ec, std::move(response));
  appending = false;
  AfterEvent();

  // Deliver the events that already reached this worker, in order. A
  // second disk write pauses the same queue again. A failed save leaves
  // accepted callers with a stopped driver, just like an inline failure.
  while (!appending && !deferred.empty()) {
    auto event = std::move(deferred.front());
    deferred.pop_front();
    event(*this);
  }
}

}  // namespace quorumkit::braft
