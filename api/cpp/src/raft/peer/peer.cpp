#include "quorumkit/raft/peer.h"

#include <algorithm>
#include <new>
#include <optional>
#include <thread>
#include <utility>

#include "../../instance.hpp"
#include "capture_host.hpp"
#include "export.hpp"
#include "link.hpp"
#include "membership.hpp"
#include "profile.hpp"
#include "write.hpp"

// The front desk just confirmed a correction. What can the leader send now?
// Collect the driver's updates and calls after each event. The host applies
// the updates first, outside the native stack. See Raft, sections 5.3 and 7.
namespace raft = quorumkit::raft;
using raft::peer::Edit;
using raft::peer::Endpoint;
using raft::peer::Name;
using raft::peer::Update;
using Result = quorumkit_raft_peer_result;

namespace {

using raft::peer::kCommand;
using raft::peer::kPacket;

bool Valid(quorumkit_raft_bytes bytes, size_t limit) { return bytes.size <= limit && (bytes.size == 0 || bytes.data); }

std::string_view Borrow(quorumkit_raft_bytes bytes) {
  if (!bytes.size) {
    return {};
  }

  return {reinterpret_cast<const char*>(bytes.data), bytes.size};
}

quorumkit_raft_bytes Bytes(std::string_view data) {
  return {reinterpret_cast<const uint8_t*>(data.data()), data.size()};
}

}  // namespace

struct quorumkit_raft_transfer_pool {
  raft::peer::OfferPool pool;
};

struct quorumkit_raft_transfer_hold {
  raft::detail::OfferCredit credit;
};

struct quorumkit_raft_peer {
  const std::thread::id owner = std::this_thread::get_id();
  const uint64_t instance = quorumkit::NewInstance();
  Endpoint endpoint;
  raft::peer::Membership membership;
  std::optional<raft::ReadQuorum> read;
  uint64_t reads = 0;
  raft::ReplicaView view;
  uint64_t now;
  uint64_t deadline;
  bool started = false;
  bool stopped = false;
  std::unique_ptr<raft::peer::Link> link;
  std::string reply;
  bool reply_waiting = false;
  bool preparing = false;
  std::vector<Update> updates;
  quorumkit_raft_diagnostics progress{};
  uint64_t activated = 0;
  bool reopened = false;
  std::vector<raft::peer::Call> calls;
  size_t cursor = 0;
  bool pending = false;

  quorumkit_raft_peer(raft::ReplicaConfig config, const char* directory, bool create, const char* format,
                      uint64_t start)
      : endpoint(std::move(config), {}, directory, create, format ? format : "", start), now(start) {
    Collect();
  }

  void Collect() {
    if (const auto* image = endpoint.Pending()) {
      // Reopen has no driver yet. An incoming offer may already have
      // saved a higher term. Hold every effect until validation returns.
      const auto cut = image->snapshot.position;
      progress.image = {cut.term, cut.index};
      progress.image_step = image->download ? QUORUMKIT_RAFT_IMAGE_CHECK_INSTALL : QUORUMKIT_RAFT_IMAGE_CHECK_REOPEN;
      preparing = false;
      pending = true;
      return;
    }

    auto& driver = endpoint.driver();
    raft::peer::CheckDriver(driver.GetView(view));
    membership.Observe(view);
    deadline = driver.NextDeadline().value();

    updates = endpoint.TakeUpdates();
    calls = endpoint.TakeRequests();
    cursor = 0;
    pending = !updates.empty() || !calls.empty() || (link && link->HasReply());

    // Publish only after every fallible part of the event. The snapshot
    // profile requires a representable successor even at an empty tip.
    progress.log = {{view.snapshot.term, view.snapshot.index},
                    {view.last_log.term, view.last_log.index},
                    view.snapshot.index + 1,
                    view.committed,
                    view.applied};
    progress.has_log = true;
  }

  void FinishUpdate(const Update& update) {
    progress.last_update = {update.position.term, update.position.index};
    if (update.kind == Update::Kind::kSnapshot) {
      // Only the next effect confirms activation. A closed or failed
      // callback never reaches here, even after a successful log edit.
      if (progress.image_step == QUORUMKIT_RAFT_IMAGE_ACTIVATE_REOPEN) {
        reopened = true;
      } else if (progress.image_step == QUORUMKIT_RAFT_IMAGE_ACTIVATE_INSTALL && activated < UINT64_MAX) {
        ++activated;
      }

      progress.last_restore = progress.last_update;
      progress.image_step = QUORUMKIT_RAFT_IMAGE_IDLE;
      progress.image = {};
    }
  }
};

namespace {

Result Check(const quorumkit_raft_peer* peer) {
  if (!peer || peer->owner != std::this_thread::get_id()) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  return peer->stopped ? QUORUMKIT_RAFT_PEER_STOPPED : QUORUMKIT_RAFT_PEER_OK;
}

Result Ready(const quorumkit_raft_peer* peer) {
  if (auto result = Check(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }

  return peer->pending || peer->reply_waiting ? QUORUMKIT_RAFT_PEER_NEEDS_DRAIN : QUORUMKIT_RAFT_PEER_OK;
}

template <typename Event>
std::error_code Invoke(Event& event) {
  try {
    return event();
  } catch (const std::system_error& failure) {
    return failure.code();
  } catch (const raft::peer::InvalidPacket&) {
    return std::make_error_code(std::errc::invalid_argument);
  }
}

// A parse error can leave the driver usable. A disk error can stop it
// with the same error code. Collect checks the driver before releasing
// any effects. Stop on an allocation failure at any point in the event.
template <typename Event>
Result Run(quorumkit_raft_peer* peer, uint64_t now, Event event) {
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (now < peer->now) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  try {
    peer->started = true;
    peer->now = now;
    const auto error = Invoke(event);
    peer->Collect();

    if (!error) {
      return QUORUMKIT_RAFT_PEER_OK;
    }
    if (error == std::errc::operation_not_permitted) {
      return QUORUMKIT_RAFT_PEER_NOT_LEADER;
    }
    if (error == std::errc::operation_in_progress) {
      return QUORUMKIT_RAFT_PEER_BUSY;
    }
    if (error == std::errc::invalid_argument || error == std::errc::message_size || error == std::errc::bad_message ||
        error == std::errc::operation_not_supported) {
      return QUORUMKIT_RAFT_PEER_INVALID;
    }
  } catch (...) {
    // No exception may leave the C interface.
  }

  peer->stopped = true;
  return QUORUMKIT_RAFT_PEER_STOPPED;
}

Result Change(quorumkit_raft_peer* peer, uint64_t now, const quorumkit_raft_membership* expected, Edit edit,
              const char* name, quorumkit_raft_voter_change* out) {
  if (!expected || !Name(name) || !out) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  const auto result = Run(peer, now, [&] {
    if (!peer->view.leader_ready) {
      return std::make_error_code(std::errc::operation_not_permitted);
    }

    return peer->membership.Change(peer->endpoint.driver(), now, *expected, edit, name);
  });

  if (result == QUORUMKIT_RAFT_PEER_OK) {
    *out = {peer->instance, peer->membership.change_number()};
  } else if (result == QUORUMKIT_RAFT_PEER_NOT_LEADER && peer->view.leader_ready) {
    return QUORUMKIT_RAFT_PEER_STALE;
  }
  return result;
}

}  // namespace

Result quorumkit_raft_peer_open(const quorumkit_raft_peer_options* options, uint64_t now, quorumkit_raft_peer** out) {
  if (!options || !out) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  const auto& [group, local, directory, start, voters, format] = *options;
  if (!Name(group) || !Name(local) || !directory || !*directory || (format && !Name(format))) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  try {
    raft::ReplicaConfig config{group, local, {}};
    if (start == QUORUMKIT_RAFT_BOOTSTRAP) {
      auto& peers = config.initial_voters.peers;
      if (!raft::peer::CopyVoters(voters, peers) || std::ranges::find(peers, local) == peers.end()) {
        return QUORUMKIT_RAFT_PEER_INVALID;
      }
    } else if ((start != QUORUMKIT_RAFT_REOPEN && start != QUORUMKIT_RAFT_JOIN_AS_LEARNER) || voters.count ||
               voters.names) {
      return QUORUMKIT_RAFT_PEER_INVALID;
    }

    *out = new quorumkit_raft_peer(std::move(config), directory, start != QUORUMKIT_RAFT_REOPEN, format, now);
    return QUORUMKIT_RAFT_PEER_OK;
  } catch (...) {
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

void quorumkit_raft_peer_close(quorumkit_raft_peer* peer) { delete peer; }

quorumkit_raft_export_result quorumkit_raft_peer_pin(quorumkit_raft_peer* peer, quorumkit_raft_export* job,
                                                     quorumkit_raft_log_position* cut) {
  if (!job || !cut) return QUORUMKIT_RAFT_EXPORT_INVALID;
  const auto ready = Ready(peer);
  if (ready == QUORUMKIT_RAFT_PEER_NEEDS_DRAIN) return QUORUMKIT_RAFT_EXPORT_BUSY;
  if (ready == QUORUMKIT_RAFT_PEER_STOPPED) return QUORUMKIT_RAFT_EXPORT_STOPPED;
  if (ready != QUORUMKIT_RAFT_PEER_OK) return QUORUMKIT_RAFT_EXPORT_INVALID;

  const auto result = raft::peer::Pin(peer->endpoint, job, cut);
  if (result == QUORUMKIT_RAFT_EXPORT_STOPPED) peer->stopped = true;
  return result;
}

Result quorumkit_raft_peer_retire(const char* local, const char* directory, const quorumkit_raft_membership* current) {
  if (!Name(local) || !directory || !*directory || !current) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  try {
    raft::MembershipView view;
    if (auto ec = raft::peer::CopyGuard(*current, view)) {
      return ec == std::errc::operation_not_permitted ? QUORUMKIT_RAFT_PEER_STALE : QUORUMKIT_RAFT_PEER_INVALID;
    }

    return raft::peer::Store::Retire(directory, local, view) ? QUORUMKIT_RAFT_PEER_OK : QUORUMKIT_RAFT_PEER_STALE;
  } catch (...) {
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

Result quorumkit_raft_peer_next(quorumkit_raft_peer* peer, quorumkit_raft_effect* out) {
  if (!out) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
  if (auto result = Check(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }

  if (const auto* image = peer->endpoint.Pending()) {
    if (peer->preparing) {
      return QUORUMKIT_RAFT_PEER_NEEDS_DRAIN;
    }

    const auto cut = image->snapshot.position;
    // A transport call always has a nonzero call number. Reserve zero
    // for a candidate with a fresh identity on every open or install.
    *out = {QUORUMKIT_RAFT_PREPARE_IMAGE, Bytes(image->State()), {cut.term, cut.index}, nullptr, {image->ticket, 0}};
    peer->preparing = true;
    return QUORUMKIT_RAFT_PEER_OK;
  }

  // The driver may have advanced through the whole batch. Each call to
  // next confirms only the update the host just finished. A failure can
  // leave the remaining commands committed and still waiting for replay.
  if (peer->pending && peer->cursor && peer->cursor <= peer->updates.size()) {
    peer->FinishUpdate(peer->updates[peer->cursor - 1]);
  }

  if (peer->cursor < peer->updates.size()) {
    const auto& update = peer->updates[peer->cursor++];
    const auto kind = update.kind == Update::Kind::kCommand ? QUORUMKIT_RAFT_APPLY : QUORUMKIT_RAFT_RESTORE;
    *out = {kind, Bytes(update.data), {update.position.term, update.position.index}, nullptr, {}};
    return QUORUMKIT_RAFT_PEER_OK;
  }

  if (peer->link && peer->pending) {
    // Asking for the next effect acknowledges the last apply. Only now
    // can the reply and the next batch of requests leave this voter.
    try {
      peer->link->Flush(peer->calls);
      peer->calls.clear();
    } catch (...) {
      peer->stopped = true;
      return QUORUMKIT_RAFT_PEER_STOPPED;
    }
  }

  if (peer->cursor < peer->updates.size() + peer->calls.size()) {
    const auto& call = peer->calls[peer->cursor - peer->updates.size()];
    ++peer->cursor;
    *out = {QUORUMKIT_RAFT_SEND, Bytes(call.packet), {}, call.peer.c_str(), {peer->instance, call.id}};
    return QUORUMKIT_RAFT_PEER_OK;
  }

  peer->pending = false;
  return QUORUMKIT_RAFT_PEER_EMPTY;
}

Result quorumkit_raft_peer_prepared(quorumkit_raft_peer* peer, quorumkit_raft_ticket ticket) {
  if (auto result = Check(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  const auto* image = peer->endpoint.Pending();
  if (!peer->preparing || !image || ticket.instance != image->ticket || ticket.number != 0) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  // Resume the same owner event. No driver call can run between the
  // offer and its completion. Publication can fail after the rename.
  const bool install = image->download.has_value();
  try {
    auto reply = peer->endpoint.Prepared(peer->now, image->ticket);
    if (install) {
      if (peer->link) {
        peer->link->Hold(std::move(reply));
      } else {
        peer->reply = std::move(reply);
      }
    }

    peer->preparing = false;
    peer->Collect();

    // Only a queued RESTORE asks the host to activate the private state.
    if (!peer->updates.empty() && peer->updates.front().kind == Update::Kind::kSnapshot) {
      peer->progress.image_step =
          install ? QUORUMKIT_RAFT_IMAGE_ACTIVATE_INSTALL : QUORUMKIT_RAFT_IMAGE_ACTIVATE_REOPEN;
    } else {
      peer->progress.image_step = QUORUMKIT_RAFT_IMAGE_IDLE;
      peer->progress.image = {};
    }
    return QUORUMKIT_RAFT_PEER_OK;
  } catch (...) {
    peer->progress.image_step = install ? QUORUMKIT_RAFT_IMAGE_INSTALL_FAILED : QUORUMKIT_RAFT_IMAGE_REOPEN_FAILED;
    peer->stopped = true;
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

Result quorumkit_raft_peer_inspect(quorumkit_raft_peer* peer, quorumkit_raft_peer_view* out) {
  if (!out) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }

  const auto& view = peer->view;
  *out = {view.term, view.committed, view.applied, peer->deadline, view.leader_ready};
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_diagnostics(const quorumkit_raft_peer* peer, quorumkit_raft_diagnostics* out) {
  if (!out || Check(peer) == QUORUMKIT_RAFT_PEER_INVALID) return QUORUMKIT_RAFT_PEER_INVALID;

  // Never consult the store or advance the cursor here. A failed save
  // can stop the driver while the host still needs the last observation.
  *out = peer->progress;
  out->stopped = peer->stopped;
  out->needs_drain = peer->pending || peer->reply_waiting;
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_snapshot_transfers(const quorumkit_raft_peer* peer, quorumkit_raft_snapshot_transfers* out) {
  if (!out || Check(peer) == QUORUMKIT_RAFT_PEER_INVALID) return QUORUMKIT_RAFT_PEER_INVALID;
  const auto& sent = peer->endpoint.Offers();
  *out = {sent.encoded,
          sent.bytes,
          sent.peak,
          sent.retries,
          sent.retry_bytes,
          sent.outstanding,
          sent.replies,
          sent.no_reply,
          sent.paced,
          sent.saturated,
          {sent.latest.term, sent.latest.index}};
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_installations(const quorumkit_raft_peer* peer, quorumkit_raft_installations* out) {
  if (!out || Check(peer) == QUORUMKIT_RAFT_PEER_INVALID) return QUORUMKIT_RAFT_PEER_INVALID;

  // The standalone driver has no dependency on the live peer header.
  // Check every tag before copying its edit record through the C ABI.
  using Suffix = raft::InstallProgress::Suffix;
  using Step = raft::InstallProgress::Step;
  static_assert(static_cast<int>(Suffix::kUndecided) == QUORUMKIT_RAFT_SUFFIX_UNDECIDED &&
                static_cast<int>(Suffix::kKeep) == QUORUMKIT_RAFT_SUFFIX_KEEP &&
                static_cast<int>(Suffix::kDiscard) == QUORUMKIT_RAFT_SUFFIX_DISCARD);
  static_assert(static_cast<int>(Step::kNone) == QUORUMKIT_RAFT_EDIT_NONE &&
                static_cast<int>(Step::kPublished) == QUORUMKIT_RAFT_EDIT_PUBLISHED &&
                static_cast<int>(Step::kTruncated) == QUORUMKIT_RAFT_EDIT_TRUNCATED &&
                static_cast<int>(Step::kCompacted) == QUORUMKIT_RAFT_EDIT_COMPACTED &&
                static_cast<int>(Step::kLoadReturned) == QUORUMKIT_RAFT_EDIT_LOAD_RETURNED);

  const auto& seen = peer->endpoint.Installs();
  const auto& edits = seen.edits;
  *out = {seen.offers,
          seen.image_bytes,
          seen.refused,
          seen.covered,
          seen.validated,
          seen.published,
          seen.ready,
          peer->activated,
          peer->reopened,
          {seen.latest.term, seen.latest.index},
          static_cast<uint8_t>(seen.outcome),
          static_cast<uint8_t>(seen.publication),
          static_cast<uint8_t>(edits.suffix),
          static_cast<uint8_t>(edits.through),
          {edits.cut.term, edits.cut.index},
          edits.first_index};
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_progress(quorumkit_raft_peer* peer, quorumkit_raft_application_progress* out) {
  if (!out || Check(peer) == QUORUMKIT_RAFT_PEER_INVALID) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  // The stopped driver and store may be unusable. These two fields live
  // until the owner closes the peer.
  *out = {peer->endpoint.config().group_id.c_str(), peer->progress.last_update};
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_leadership(quorumkit_raft_peer* peer, const char** known_leader, bool* transferring) {
  if (!known_leader || !transferring) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }

  const auto& view = peer->view;
  *known_leader = view.known_leader ? view.known_leader->c_str() : nullptr;
  *transferring = view.transferring;
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_transfer(quorumkit_raft_peer* peer, uint64_t now, uint64_t term, const char* target) {
  if (!Name(target)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  return Run(peer, now, [&] {
    if (!peer->view.leader_ready || peer->view.term != term) {
      return std::make_error_code(std::errc::operation_not_permitted);
    }

    // Handing the group to this same process would never start an election.
    if (peer->endpoint.config().local_peer == target) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    return peer->endpoint.driver().TransferLeadership(now, term, target);
  });
}

Result quorumkit_raft_peer_tick(quorumkit_raft_peer* peer, uint64_t now) {
  return Run(peer, now, [&] { return peer->endpoint.driver().Tick(now); });
}

Result quorumkit_raft_peer_submit(quorumkit_raft_peer* peer, uint64_t now, uint64_t term, quorumkit_raft_bytes command,
                                  quorumkit_raft_log_position* out) {
  if (!out || !Valid(command, kCommand)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  raft::LogPosition position{};
  auto result = Run(peer, now, [&] {
    if (!peer->view.leader_ready) {
      return std::make_error_code(std::errc::operation_not_permitted);
    }

    return peer->endpoint.driver().Submit(now, term, Borrow(command), position);
  });

  if (result == QUORUMKIT_RAFT_PEER_OK) {
    *out = {position.term, position.index};
  }
  return result;
}

Result quorumkit_raft_peer_queue_write(quorumkit_raft_peer* peer, uint64_t term, uint64_t deadline,
                                       quorumkit_raft_bytes command, quorumkit_raft_write** out) {
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (!out || !Valid(command, kCommand)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
  if (deadline <= peer->now) {
    return QUORUMKIT_RAFT_PEER_CANCELLED;
  }
  if (!peer->view.leader_ready || peer->view.term != term) {
    return QUORUMKIT_RAFT_PEER_NOT_LEADER;
  }

  try {
    *out = new quorumkit_raft_write(peer->instance, term, deadline, Borrow(command));
    return QUORUMKIT_RAFT_PEER_OK;
  } catch (...) {
    // No call reached the driver. The owner can drain its queue first.
    return QUORUMKIT_RAFT_PEER_BUSY;
  }
}

Result quorumkit_raft_peer_start_write(quorumkit_raft_peer* peer, uint64_t now, quorumkit_raft_write* write,
                                       quorumkit_raft_log_position* out) {
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (!write || !out || write->instance != peer->instance || now < peer->now) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  // Even an expired call advances the host clock. A later queue entry
  // cannot start with a time from before this deadline.
  peer->now = now;
  if (auto result = write->Start(now); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }

  // Cancellation during the save can end the wait. Always finish the
  // submission so the host can drain every committed command.
  const auto result = quorumkit_raft_peer_submit(peer, now, write->term, Bytes(write->command), &write->proposal);
  std::string{}.swap(write->command);
  if (result == QUORUMKIT_RAFT_PEER_OK) {
    *out = write->proposal;
  } else if (result == QUORUMKIT_RAFT_PEER_STOPPED) {
    write->Cancel();
  } else {
    write->Refused();
  }

  return result;
}

Result quorumkit_raft_peer_check_write(quorumkit_raft_peer* peer, uint64_t now, quorumkit_raft_write* write,
                                       quorumkit_raft_commit_position* out) {
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (!write || !out || write->instance != peer->instance || now < peer->now) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  peer->now = now;
  const auto result = write->Check(now, peer->view.term, peer->view.applied);
  if (result == QUORUMKIT_RAFT_PEER_OK) {
    *out = {peer->endpoint.config().group_id.c_str(), write->proposal};
  }
  return result;
}

Result quorumkit_raft_write_cancel(quorumkit_raft_write* write) {
  return write ? write->Cancel() : QUORUMKIT_RAFT_PEER_INVALID;
}

void quorumkit_raft_write_close(quorumkit_raft_write* write) { delete write; }

Result quorumkit_raft_peer_check_applied(quorumkit_raft_peer* peer, quorumkit_raft_commit_position commit) {
  // The driver can be ahead of the host until the last APPLY or RESTORE
  // returns. Require the same drain as a fresh quorum read.
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (!Name(commit.group)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  try {
    const raft::LogPosition position{commit.position.term, commit.position.index};
    const auto error = peer->endpoint.driver().CheckApplied(commit.group, position);
    if (!error) {
      return QUORUMKIT_RAFT_PEER_OK;
    }
    if (error == std::errc::resource_unavailable_try_again) {
      return QUORUMKIT_RAFT_PEER_PENDING;
    }
    if (error == std::errc::invalid_argument) {
      return QUORUMKIT_RAFT_PEER_INVALID;
    }
  } catch (...) {
    // No exception may leave the C interface.
  }

  peer->stopped = true;
  return QUORUMKIT_RAFT_PEER_STOPPED;
}

Result quorumkit_raft_peer_begin_read(quorumkit_raft_peer* peer, uint64_t now, uint64_t term,
                                      quorumkit_raft_quorum_read* out) {
  if (!out) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  raft::ReadQuorum read;
  const auto result = Run(peer, now, [&] {
    if (!peer->view.leader_ready) {
      return std::make_error_code(std::errc::operation_not_permitted);
    }
    if (peer->reads == UINT64_MAX) {
      return std::make_error_code(std::errc::value_too_large);
    }

    return peer->endpoint.driver().BeginReadQuorum(now, term, read);
  });

  // A refusal leaves the earlier reader's round intact.
  if (result == QUORUMKIT_RAFT_PEER_OK) {
    peer->read = std::move(read);
    *out = {peer->instance, ++peer->reads};
  }
  return result;
}

Result quorumkit_raft_peer_check_read(quorumkit_raft_peer* peer, quorumkit_raft_quorum_read read) {
  // The driver advances its applied index when it queues an update.
  // Ready also waits for the host to finish applying those updates.
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (read.instance != peer->instance || read.number != peer->reads || !peer->read) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  try {
    const auto error = peer->endpoint.driver().CheckReadQuorum(*peer->read);
    if (error == std::errc::resource_unavailable_try_again) {
      return QUORUMKIT_RAFT_PEER_PENDING;
    }

    // A later caller needs its own quorum, even in the same term.
    peer->read.reset();
    if (!error) {
      return QUORUMKIT_RAFT_PEER_OK;
    }
    if (error == std::errc::operation_not_permitted) {
      return QUORUMKIT_RAFT_PEER_NOT_LEADER;
    }
    if (error == std::errc::operation_in_progress) {
      return QUORUMKIT_RAFT_PEER_BUSY;
    }
  } catch (...) {
    // Treat a driver failure like a failed event. No reply can leave.
  }

  peer->stopped = true;
  return QUORUMKIT_RAFT_PEER_STOPPED;
}

Result quorumkit_raft_peer_read_membership(quorumkit_raft_peer* peer, uint64_t now, uint64_t term,
                                           quorumkit_raft_membership_read* out) {
  if (!out) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  const auto result = Run(peer, now, [&] {
    if (!peer->view.leader_ready) {
      return std::make_error_code(std::errc::operation_not_permitted);
    }

    return peer->membership.Read(peer->endpoint.driver(), now, term);
  });

  if (result == QUORUMKIT_RAFT_PEER_OK) {
    *out = {peer->instance, peer->membership.read_number()};
  }
  return result;
}

Result quorumkit_raft_peer_check_membership(quorumkit_raft_peer* peer, quorumkit_raft_membership_read read,
                                            quorumkit_raft_membership* out) {
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (!out || read.instance != peer->instance) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  try {
    return peer->membership.CheckRead(peer->endpoint.driver(), read.number, *out);
  } catch (...) {
    peer->stopped = true;
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

Result quorumkit_raft_peer_add_voter(quorumkit_raft_peer* peer, uint64_t now, const quorumkit_raft_membership* expected,
                                     const char* learner, quorumkit_raft_voter_change* out) {
  return Change(peer, now, expected, Edit::kAdd, learner, out);
}

Result quorumkit_raft_peer_remove_voter(quorumkit_raft_peer* peer, uint64_t now,
                                        const quorumkit_raft_membership* expected, const char* voter,
                                        quorumkit_raft_voter_change* out) {
  return Change(peer, now, expected, Edit::kRemove, voter, out);
}

Result quorumkit_raft_peer_check_change(quorumkit_raft_peer* peer, quorumkit_raft_voter_change change,
                                        quorumkit_raft_commit_position* out) {
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (!out || change.instance != peer->instance) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  return peer->membership.CheckChange(change.number, peer->endpoint.config().group_id, *out);
}

Result quorumkit_raft_peer_connect(quorumkit_raft_peer* peer, const char* directory, uint32_t timeout_ms) {
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (!directory || !*directory || !timeout_ms || timeout_ms > 60000 || peer->started || peer->link) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

#ifdef QUORUMKIT_RAFT_TLS
  try {
    return raft::peer::Connect(peer->endpoint.config(), directory, timeout_ms, peer->link);
  } catch (...) {
    peer->stopped = true;
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
#else
  return QUORUMKIT_RAFT_PEER_UNAVAILABLE;
#endif
}

Result quorumkit_raft_peer_wait(quorumkit_raft_peer* peer, uint64_t now, uint32_t wait_ms) {
  if (auto result = Ready(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (!peer->link || now < peer->now) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  try {
    peer->now = now;
    const auto left = peer->deadline > now ? peer->deadline - now : 0;
    peer->link->Wait(std::min<uint64_t>(left, wait_ms));
    return QUORUMKIT_RAFT_PEER_OK;
  } catch (...) {
    peer->stopped = true;
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

Result quorumkit_raft_peer_step(quorumkit_raft_peer* peer, uint64_t now) {
  return Run(peer, now, [&] {
    if (!peer->link) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    // A busy socket must not starve heartbeats. Leave any packet in the
    // link for the next step when a timer falls due during the wait.
    if (now >= peer->deadline) {
      return peer->endpoint.driver().Tick(now);
    }

    return peer->link->Step(peer->endpoint, now);
  });
}

Result quorumkit_raft_peer_deliver(quorumkit_raft_peer* peer, uint64_t now, const char* sender,
                                   quorumkit_raft_bytes request) {
  if (!Name(sender) || !Valid(request, kPacket)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  return Run(peer, now, [&] {
    if (peer->link) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    peer->reply = peer->endpoint.Receive(now, sender, Borrow(request));
    peer->reply_waiting = true;
    return std::error_code{};
  });
}

Result quorumkit_raft_peer_take_reply(quorumkit_raft_peer* peer, quorumkit_raft_bytes* reply) {
  if (!reply) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
  if (auto result = Check(peer); result != QUORUMKIT_RAFT_PEER_OK) {
    return result;
  }
  if (!peer->reply_waiting) {
    return QUORUMKIT_RAFT_PEER_EMPTY;
  }

  // The cursor advances when the host receives an update. Only the
  // following call to next confirms that the application finished it.
  if (peer->endpoint.Pending() || (!peer->updates.empty() && peer->pending && peer->cursor <= peer->updates.size())) {
    return QUORUMKIT_RAFT_PEER_NEEDS_DRAIN;
  }

  *reply = Bytes(peer->reply);
  peer->reply_waiting = false;
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_complete(quorumkit_raft_peer* peer, uint64_t now, const char* sender,
                                    quorumkit_raft_ticket ticket, quorumkit_raft_bytes reply) {
  if (!Name(sender) || !Valid(reply, kPacket)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  return Run(peer, now, [&] {
    if (peer->link || ticket.instance != peer->instance || !ticket.number) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    return peer->endpoint.Complete(now, sender, ticket.number, Borrow(reply));
  });
}

namespace {

quorumkit_raft_snapshot_save Copy(const raft::peer::SnapshotSave& save) {
  return {static_cast<uint8_t>(save.result),
          static_cast<uint8_t>(save.trigger),
          {save.cut.term, save.cut.index},
          save.owner_ms,
          save.state_bytes,
          save.image_bytes,
          save.elapsed_ns,
          save.encode_ns,
          save.publish_ns};
}

}  // namespace

Result quorumkit_raft_transfer_pool_open(const quorumkit_raft_transfer_limits* limits,
                                         quorumkit_raft_transfer_pool** out) {
  if (!limits || !out || limits->packet_copies < 2) return QUORUMKIT_RAFT_PEER_INVALID;

  using Pool = raft::peer::OfferPool;
  const auto clock = limits->shared_ticks ? Pool::Clock::kSharedTicks : Pool::Clock::kMonotonic;
  try {
    Pool pool({limits->jobs, limits->memory_bytes, limits->packet_copies, limits->turn_ms}, clock);
    *out = new quorumkit_raft_transfer_pool{std::move(pool)};
    return QUORUMKIT_RAFT_PEER_OK;
  } catch (const std::invalid_argument&) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  } catch (...) {
    return QUORUMKIT_RAFT_PEER_BUSY;
  }
}

void quorumkit_raft_transfer_pool_close(quorumkit_raft_transfer_pool* pool) { delete pool; }

Result quorumkit_raft_transfer_pool_read(const quorumkit_raft_transfer_pool* pool, quorumkit_raft_transfer_usage* out) {
  if (!pool || !out) return QUORUMKIT_RAFT_PEER_INVALID;
  const auto usage = pool->pool.Usage();
  if (!usage) return QUORUMKIT_RAFT_PEER_EMPTY;

  *out = {usage->jobs, usage->bytes, usage->peak_jobs, usage->peak_bytes, usage->waiting};
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_hold_transfer(const quorumkit_raft_peer* peer, quorumkit_raft_ticket ticket,
                                         quorumkit_raft_transfer_hold** out) {
  if (auto status = Check(peer); status != QUORUMKIT_RAFT_PEER_OK) return status;
  if (!out || !peer->pending || peer->endpoint.Pending() || ticket.instance != peer->instance ||
      peer->cursor <= peer->updates.size()) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }

  // SEND is the only effect that advances past the updates. Refuse an
  // earlier call even when the transport has yet to answer its ticket.
  const auto& call = peer->calls[peer->cursor - peer->updates.size() - 1];
  if (call.id != ticket.number) return QUORUMKIT_RAFT_PEER_INVALID;
  if (!call.credit) return QUORUMKIT_RAFT_PEER_EMPTY;
  auto* hold = new (std::nothrow) quorumkit_raft_transfer_hold{call.credit};
  if (!hold) return QUORUMKIT_RAFT_PEER_BUSY;
  *out = hold;
  return QUORUMKIT_RAFT_PEER_OK;
}

void quorumkit_raft_transfer_hold_close(quorumkit_raft_transfer_hold* hold) { delete hold; }

namespace {

template <typename Configure>
Result ConfigureTransfers(quorumkit_raft_peer* peer, Configure configure) {
  if (auto status = Ready(peer); status != QUORUMKIT_RAFT_PEER_OK) return status;
  try {
    configure(peer->endpoint);
    return QUORUMKIT_RAFT_PEER_OK;
  } catch (const std::invalid_argument&) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  } catch (const std::bad_alloc&) {
    return QUORUMKIT_RAFT_PEER_BUSY;
  } catch (...) {
    peer->stopped = true;
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

}  // namespace

Result quorumkit_raft_peer_share_snapshot_transfers(quorumkit_raft_peer* peer,
                                                    const quorumkit_raft_transfer_pool* pool) {
  if (!pool) return QUORUMKIT_RAFT_PEER_INVALID;
  return ConfigureTransfers(peer, [&](Endpoint& voter) { voter.ShareTransfers(pool->pool); });
}

Result quorumkit_raft_peer_share_snapshot_installs(quorumkit_raft_peer* peer,
                                                   const quorumkit_raft_transfer_pool* pool) {
  if (!pool) return QUORUMKIT_RAFT_PEER_INVALID;
  return ConfigureTransfers(peer, [&](Endpoint& voter) { voter.ShareInstalls(pool->pool); });
}

Result quorumkit_raft_peer_pace_snapshot_transfers(quorumkit_raft_peer* peer, uint64_t bytes_per_second,
                                                   uint64_t burst_bytes) {
  return ConfigureTransfers(peer, [&](Endpoint& voter) { voter.PaceTransfers({bytes_per_second, burst_bytes}); });
}

Result quorumkit_raft_peer_plan_snapshot(quorumkit_raft_peer* peer, uint64_t now,
                                         const quorumkit_raft_snapshot_policy* policy, uint8_t request,
                                         quorumkit_raft_snapshot_advice* out) {
  if (!policy || !out) return QUORUMKIT_RAFT_PEER_INVALID;
  // A driver can be ahead of an unfinished callback. Only a complete
  // drain can identify the application state that the owner can freeze.
  if (auto status = Ready(peer); status != QUORUMKIT_RAFT_PEER_OK) return status;
  if (now < peer->now || peer->endpoint.Format().empty()) return QUORUMKIT_RAFT_PEER_INVALID;

  const auto limits = raft::peer::Policy(*policy);
  raft::SnapshotPlan plan;
  try {
    const auto error =
        peer->endpoint.driver().PlanSnapshot(now, limits, static_cast<raft::SnapshotCheck>(request), plan);
    if (error == std::errc::invalid_argument) return QUORUMKIT_RAFT_PEER_INVALID;
    if (error == std::errc::operation_in_progress) return QUORUMKIT_RAFT_PEER_BUSY;
    raft::peer::CheckDriver(error);
  } catch (...) {
    peer->stopped = true;
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }

  const auto& log = plan.usage;
  const auto changed = log.changes.value_or(raft::LogUsage::Changes{});
  *out = {{static_cast<uint8_t>(plan.action), plan.deadline_ms.value_or(0)},
          {log.snapshot.term, log.snapshot.index},
          {log.tip.term, log.tip.index},
          log.applied,
          log.since_snapshot.bytes.value_or(0),
          log.waiting.bytes.value_or(0),
          changed.latest_index,
          changed.oldest_ms.value_or(0),
          log.since_snapshot.bytes.has_value(),
          changed.oldest_ms.has_value()};
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_request_capture(quorumkit_raft_peer* peer, uint64_t now, uint64_t minimum,
                                           quorumkit_raft_capture_interest* out) {
  if (!out) return QUORUMKIT_RAFT_PEER_INVALID;
  if (auto status = Ready(peer); status != QUORUMKIT_RAFT_PEER_OK) return status;
  if (now < peer->now) return QUORUMKIT_RAFT_PEER_INVALID;

  raft::peer::CaptureInterest order;
  try {
    const auto error = peer->endpoint.RequestCapture(now, minimum, order);
    if (error == std::errc::invalid_argument) return QUORUMKIT_RAFT_PEER_INVALID;
    if (error == std::errc::operation_in_progress) return QUORUMKIT_RAFT_PEER_BUSY;
    raft::peer::CheckDriver(error);
  } catch (...) {
    peer->stopped = true;
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }

  // Freeze the target once. A later check must never chase the moving
  // application cursor or count a worker's return as a publication.
  using Place = raft::peer::CaptureInterest::Place;
  quorumkit_raft_capture_wait wait{};
  if (order.place != Place::kBehind && order.place != Place::kCovered) wait = {peer->instance, order.target};
  *out = {static_cast<uint8_t>(order.place), {order.base.term, order.base.index}, order.wanted, wait};
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_check_capture(quorumkit_raft_peer* peer, uint64_t now, quorumkit_raft_capture_wait wait,
                                         quorumkit_raft_capture_interest* out) {
  if (!out || !wait.instance || !wait.target || wait.target >= INT64_MAX) return QUORUMKIT_RAFT_PEER_INVALID;
  if (auto status = Ready(peer); status != QUORUMKIT_RAFT_PEER_OK) return status;
  if (wait.instance != peer->instance) return QUORUMKIT_RAFT_PEER_STALE;
  return quorumkit_raft_peer_request_capture(peer, now, wait.target, out);
}

Result quorumkit_raft_peer_reserve_capture(quorumkit_raft_peer* peer, const quorumkit_raft_capture_pool* pool,
                                           uint64_t now, const quorumkit_raft_capture_request* request,
                                           quorumkit_raft_capture_admission* out) {
  if (!pool || !request || !out) return QUORUMKIT_RAFT_PEER_INVALID;
  if (auto status = Ready(peer); status != QUORUMKIT_RAFT_PEER_OK) return status;
  if (now < peer->now) return QUORUMKIT_RAFT_PEER_INVALID;

  try {
    auto result = peer->endpoint.ReserveCapture(pool->pool, now, raft::peer::Request(*request));
    return raft::peer::Admission(peer->instance, std::move(result), *out);
  } catch (const std::bad_alloc&) {
    // No application state has been frozen and no disk call has started.
    return QUORUMKIT_RAFT_PEER_BUSY;
  } catch (...) {
    peer->stopped = true;
    return QUORUMKIT_RAFT_PEER_STOPPED;
  }
}

Result quorumkit_raft_peer_publish_capture(quorumkit_raft_peer* peer, uint64_t now,
                                           quorumkit_raft_capture_ticket* ticket, quorumkit_raft_bytes state,
                                           quorumkit_raft_log_position* cut) {
  if (!ticket || !cut || (state.size && !state.data)) return QUORUMKIT_RAFT_PEER_INVALID;
  if (auto status = Ready(peer); status != QUORUMKIT_RAFT_PEER_OK) return status;
  if (peer->instance != ticket->instance) return QUORUMKIT_RAFT_PEER_STALE;
  if (!ticket->lease || now < peer->now) return QUORUMKIT_RAFT_PEER_INVALID;

  // Once the owning voter takes the ticket even a refusal spends it.
  // Check the declared size before creating a view of the input.
  auto lease = std::move(*ticket->lease);
  ticket->lease.reset();
  if (state.size > lease.Limit()) return QUORUMKIT_RAFT_PEER_SNAPSHOT_TOO_LARGE;

  bool stale = false;
  const auto result = Run(peer, now, [&] {
    const auto error = peer->endpoint.PublishCapture(now, std::move(lease), Borrow(state));
    // A private stage can run out of space after admission. Run still
    // checks the driver, so a failed prefix edit stops the voter.
    if (error == std::errc::no_space_on_device) return std::make_error_code(std::errc::operation_in_progress);
    if (error == std::errc::timed_out || error == std::errc::operation_canceled) {
      stale = true;
      return std::error_code{};
    }
    return error;
  });
  if (result != QUORUMKIT_RAFT_PEER_OK) return result;
  if (stale) return QUORUMKIT_RAFT_PEER_STALE;

  // Only the complete driver event establishes the actual durable cut.
  const auto saved = peer->view.snapshot;
  *cut = {saved.term, saved.index};
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_latest_save(const quorumkit_raft_peer* peer, quorumkit_raft_snapshot_save* out) {
  if (!out || Check(peer) == QUORUMKIT_RAFT_PEER_INVALID) return QUORUMKIT_RAFT_PEER_INVALID;
  const auto& latest = peer->endpoint.Saves().Latest();
  if (!latest) return QUORUMKIT_RAFT_PEER_EMPTY;

  *out = Copy(*latest);
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_take_saves(quorumkit_raft_peer* peer, quorumkit_raft_snapshot_saves* out) {
  if (!out || Check(peer) == QUORUMKIT_RAFT_PEER_INVALID) return QUORUMKIT_RAFT_PEER_INVALID;

  // The batch owns its fixed records. Nothing below can allocate or
  // run an application callback after removing them from the owner.
  const auto batch = peer->endpoint.Saves().Take();
  *out = {};
  out->count = batch.count;
  out->dropped = batch.dropped;
  for (size_t i = 0; i < batch.count; ++i) out->records[i] = Copy(batch.records[i]);
  return QUORUMKIT_RAFT_PEER_OK;
}

Result quorumkit_raft_peer_snapshot(quorumkit_raft_peer* peer, uint64_t now, quorumkit_raft_bytes state) {
  static_assert(QUORUMKIT_RAFT_MAX_SNAPSHOT_BYTES == raft::peer::kSnapshotState);
  if (!peer || (state.size && !state.data)) {
    return QUORUMKIT_RAFT_PEER_INVALID;
  }
  if (state.size > raft::peer::kSnapshotState) {
    // Refuse before borrowing the buffer. An invalid owner or clock
    // cannot change the observation, even through this fast path.
    if (Ready(peer) == QUORUMKIT_RAFT_PEER_OK && now >= peer->now) {
      raft::peer::SaveAttempt attempt(peer->endpoint.Saves(), now, state.size, raft::SnapshotPlan::Action::kManual);
      attempt.Result(raft::peer::SaveResult::kTooLarge);
    }
    return QUORUMKIT_RAFT_PEER_SNAPSHOT_TOO_LARGE;
  }

  return Run(peer, now, [&] { return peer->endpoint.SaveSnapshot(now, Borrow(state)); });
}
