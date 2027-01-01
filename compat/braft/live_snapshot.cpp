// Can a voter apply Steve while its snapshot writer still has Dave?
// Freeze the image at one applied index, then let the replica keep working.
#include "live_internal.hpp"

namespace quorumkit::braft {

void LiveReplica::Impl::ReportCapture(CaptureTrigger trigger, std::error_code error, bool skipped) {
  if (!callbacks.captured) {
    return;
  }

  // Read the cut after the log edit. A failed publication can leave a
  // new image on disk before the driver has moved its first index.
  ReplicaView view;
  if (!error) {
    error = driver->GetView(view);
  }
  if (error) {
    callbacks.captured({trigger, CaptureOutcome::kFailed, std::nullopt, error});
    return;
  }

  const auto outcome = skipped ? CaptureOutcome::kSkipped : CaptureOutcome::kSaved;
  callbacks.captured({trigger, outcome, view.snapshot, {}});
}

void LiveReplica::Impl::SaveSnapshot(TimeMs now, Completion done, CaptureTrigger trigger) {
  const auto finish = [&](std::error_code error, bool skipped = false) {
    ReportCapture(trigger, error, skipped);
    if (done) {
      done(error);
    }
  };

  if (!callbacks.capture && !callbacks.freeze && !options.driver.snapshot_backend) {
    return finish(std::make_error_code(std::errc::invalid_argument));
  }

  ReplicaView view;
  if (auto ec = driver->GetView(view)) {
    return finish(ec);
  }

  if (saving) {
    return finish(std::make_error_code(std::errc::operation_in_progress));
  }

  if (view.applied - view.snapshot.index < options.snapshot_min_index_gap) {
    return finish({}, true);
  }

  // An inline callback or registered backend can borrow live state.
  if (!callbacks.freeze) {
    return finish(driver->SaveSnapshot(now, callbacks.capture));
  }

  auto write = std::make_shared<SnapshotWrite>();
  if (auto ec = driver->PrepareSnapshot(now, *write)) {
    return finish(ec);
  }

  StagedSnapshot::Capture image;
  if (auto ec = callbacks.freeze(view.applied, image)) {
    return finish(ec);
  }

  if (!image) {
    return finish(std::make_error_code(std::errc::invalid_argument));
  }

  // Stop keeps the directory lock until this completion runs. Use the
  // worker directly so a full ingress queue cannot drop the completion.
  saving = true;
  downloads.Post([weak = weak_from_this(), write = std::move(write), image = std::move(image), done = std::move(done),
                  trigger]() mutable {
    const auto error = write->Run(image);
    image = {};

    if (auto self = weak.lock()) {
      self->worker.Post([weak, write = std::move(write), error, done = std::move(done), trigger]() mutable {
        if (auto state = weak.lock()) {
          state->FinishSnapshot(std::move(write), error, std::move(done), trigger);
        }
      });
    }
  });
}

void LiveReplica::Impl::FinishSnapshot(std::shared_ptr<SnapshotWrite> write, std::error_code error, Completion done,
                                       CaptureTrigger trigger) {
  if (!error) {
    error = driver->PublishSnapshot(detail::LiveNow(), *write);
  }

  // Remove any private files before another owner can open the directory.
  write.reset();
  saving = false;

  ReportCapture(trigger, error, false);
  if (done) {
    done(error);
    done = {};
  }

  AfterEvent();
  MaybeFinishStop();
}

}  // namespace quorumkit::braft
