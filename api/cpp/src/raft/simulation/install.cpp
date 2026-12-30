// B has decoded a snapshot. Can A count B's reply yet? Hold the call
// through publication, log repair and activation (Raft, Figure 13).
#include <utility>

#include "schedule.hpp"

namespace quorumkit::raft::simulation {
namespace {

bool Matches(const SnapshotMetadata& offered, const SnapshotMetadata& saved) {
  return offered.position.index == saved.position.index && offered.position.term == saved.position.term &&
         offered.voters.peers == saved.voters.peers && offered.voters.old_peers == saved.voters.old_peers;
}

}  // namespace

void Schedule::Validate(size_t peer, std::shared_ptr<const Image> image) {
  // The same owner can install two different cuts without restarting.
  // A late callback from the first install cannot finish the second.
  restore_ =
      Restore{{group_, peer, voters[peer].generation, NewInstance(), Restore::Phase::kValidate}, std::move(image)};
}

void Schedule::ReceiveImage(size_t target, Flight flight) {
  const auto& offer = std::get<protocol::SnapshotRequest>(*flight.request);
  if (!flight.image || !Matches(offer.snapshot, flight.image->metadata)) {
    throw std::logic_error("Raft snapshot packet lost its image");
  }

  SnapshotAdmission admission;
  Check(voters[target].driver->BeginSnapshotInstall(Now(), offer, [] { return std::error_code{}; }, admission));
  if (const auto* done = std::get_if<protocol::SnapshotResponse>(&admission)) {
    // A covered retry needs no new application state.
    flight.reply = *done;
    Send(target);
    Return(std::move(flight));
    return;
  }

  Validate(target, std::move(flight.image));
  install_ = Install{std::get<uint64_t>(admission), std::move(flight)};
}

void Schedule::Publish(size_t peer) {
  auto& voter = voters[peer];
  const auto& image = restore_->image;
  StagedInstall stage;
  stage.verify = [&](const SnapshotMetadata& expected) {
    return Matches(expected, image->metadata) ? std::error_code{} : std::make_error_code(std::errc::invalid_argument);
  };
  stage.actions.publish = [&] {
    voter.published = image;
    return std::error_code{};
  };
  stage.actions.load = [&] {
    restore_->ticket.phase = Restore::Phase::kActivate;
    return std::error_code{};
  };

  // The driver checks the download and current term before it invokes
  // either action. A superseded download never reaches activation.
  protocol::SnapshotResponse reply;
  Check(voter.driver->CompleteSnapshotInstall(Now(), install_->download, &stage, reply));
  install_->call.reply = reply;
}

bool Schedule::Finish(Restore::Ticket ticket) {
  if (!restore_ || restore_->ticket != ticket) {
    return false;
  }

  if (ticket.phase == Restore::Phase::kValidate) {
    if (install_) {
      Publish(ticket.peer);
    } else {
      Open(ticket.peer);
    }

    if (restore_->ticket.phase == Restore::Phase::kActivate) {
      return true;
    }
  }

  restore_.reset();
  Send(ticket.peer);
  if (auto install = std::exchange(install_, {})) {
    Return(std::move(install->call));
  }
  return true;
}

}  // namespace quorumkit::raft::simulation
