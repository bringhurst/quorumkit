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

Update::Ticket Schedule::Ticket(size_t peer, Update::Phase phase) const {
  return {group_, peer, voters[peer].generation, NewInstance(), phase};
}

void Schedule::Validate(size_t peer, std::shared_ptr<const Image> image) {
  updates_.push_back({Ticket(peer, Update::Phase::kValidate), image->metadata.position, std::move(image), {}});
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
  download_ = std::get<uint64_t>(admission);
  Return(std::move(flight));
}

void Schedule::Publish(size_t peer) {
  auto& voter = voters[peer];
  const auto& image = Pending()->image;
  StagedInstall stage;
  stage.verify = [&](const SnapshotMetadata& expected) {
    return Matches(expected, image->metadata) ? std::error_code{} : std::make_error_code(std::errc::invalid_argument);
  };
  stage.actions.publish = [&] {
    voter.published = image;
    return std::error_code{};
  };
  stage.actions.load = [&] {
    updates_.front().ticket = Ticket(peer, Update::Phase::kActivate);
    return std::error_code{};
  };

  // The driver checks the download and current term before it invokes
  // either action. A superseded download never reaches activation.
  protocol::SnapshotResponse reply;
  Check(voter.driver->CompleteSnapshotInstall(Now(), *download_, &stage, reply));
  download_.reset();
  response_->reply = reply;
}

bool Schedule::Finish(Update::Ticket ticket) {
  if (!Pending() || Pending()->ticket != ticket) {
    return false;
  }

  if (ticket.phase == Update::Phase::kValidate) {
    if (download_) {
      Publish(ticket.peer);
    } else {
      Open(ticket.peer);
    }

    if (Pending()->ticket.phase == Update::Phase::kActivate) {
      return true;
    }
  }

  // An append can commit several commands. Keep the reply private
  // until the host confirms the last one.
  updates_.pop_front();
  if (!Pending()) {
    Send(ticket.peer);
    if (auto call = std::exchange(response_, {})) {
      Return(std::move(*call));
    }
  }
  return true;
}

}  // namespace quorumkit::raft::simulation
