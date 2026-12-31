// The source committed 21. Does that make the next position 22? The
// new group starts with an empty log. Its only voter elects itself and
// saves the approved state at its own first committed entry.
#include "seed.hpp"

#include <sys/stat.h>

#include "proto_file.hpp"
#include "publish.hpp"
#include "record.hpp"
#include "spool.hpp"

namespace quorumkit::backup::recovery {
namespace {

namespace fs = std::filesystem;
namespace peer = raft::peer;
using peer::CheckDriver;

constexpr auto kIntent = "import";
constexpr auto kStarted = "starting";
constexpr auto kReady = "reopened";
constexpr auto kDone = "published";
constexpr auto kStage = "building";
constexpr auto kSeed = "seed";

bool Directory(const fs::path& path) {
  const auto status = fs::symlink_status(path);
  if (status.type() == fs::file_type::not_found) return false;
  if (!fs::is_directory(status)) throw std::runtime_error("Expected a seed directory");
  return true;
}

std::optional<std::string> Read(const fs::path& root, const char* name) { return detail::ReadPrivate(root, name, 512); }

void Save(const fs::path& root, const char* name, const std::string& record) {
  if (auto previous = Read(root, name)) {
    if (*previous != record) throw std::runtime_error("Conflicting seed record");
    return;
  }
  CheckDriver(braft::detail::WriteProtoFile(root, name, record).error);
}

bool Alone(const raft::VoterConfiguration& voters, const std::string& local) {
  return voters.old_peers.empty() && voters.peers.size() == 1 && voters.peers.front() == local;
}

bool Same(raft::LogPosition first, raft::LogPosition second) {
  return first.term == second.term && first.index == second.index;
}

raft::ReplicaView Isolated(peer::Endpoint& voter) {
  raft::ReplicaView view;
  CheckDriver(voter.driver().GetView(view));
  if (view.changing_voters || !Alone(view.voters, voter.config().local_peer) || !voter.TakeRequests().empty()) {
    throw std::runtime_error("Expected a single isolated voter");
  }
  return view;
}

void Bootstrap(peer::Endpoint& voter, std::string_view state) {
  (void)Isolated(voter);
  const auto election = voter.driver().NextDeadline();
  if (!election) throw std::runtime_error("Missing seed election");

  // This voter has no transport. Advance its clock to the one pending
  // election. Only opening entries can precede the first snapshot.
  CheckDriver(voter.driver().Tick(*election));
  const auto view = Isolated(voter);
  if (view.role != raft::Role::kLeader || !view.leader_ready || !view.applied || view.applied != view.committed ||
      view.applied != view.last_log.index || view.term != view.last_log.term || !voter.TakeUpdates().empty()) {
    throw std::runtime_error("Unexpected work in the private seed");
  }
  CheckDriver(voter.SaveSnapshot(*election, state));
}

}  // namespace

Seed::Seed(Claim claim, SeedRequest request)
    : claim_(std::move(claim)),
      request_(std::move(request)),
      source_(claim_.Verified()),
      source_digest_(Hash(*source_.record)) {
  const auto& approved = claim_.Decision();
  if (request_.group != approved.group || request_.peer != approved.roster.front() ||
      request_.format != source_.view.format) {
    throw std::invalid_argument("Wrong seed, group or application format");
  }
}

void Seed::Enter(Step expected) {
  if (step_ != expected) throw std::logic_error("Wrong seed import step");
  // A failed save or uncertain rename ends the attempt. A fresh owner
  // must read both names and sync the workspace before resuming.
  step_ = Step::kClosed;
  claim_.Check();
}

namespace {

std::string Marker(std::string_view phase, const Ticket& ticket, const Digest& source, raft::LogPosition old,
                   raft::LogPosition position) {
  peer::Writer out;
  out.data = "QKSI\x01";
  out.Bytes(phase);
  detail::WriteDigest(out, ticket.decision);
  detail::WriteDigest(out, source);
  out.Position(old);
  out.Position(position);
  return std::move(out.data);
}

}  // namespace

std::string Seed::Mark(std::string_view phase, raft::LogPosition position) const {
  return Marker(phase, claim_.Authority(), source_digest_, source_.view.snapshot.position, position);
}

Seed::Publication Seed::Published(const Claim& owner) {
  const auto source = owner.Verified();
  const auto& root = owner.Root();
  const auto done = Read(root, kDone);
  if (!done || done->size() < 16 || Directory(root / kStage) || !Directory(root / kSeed)) {
    throw std::runtime_error("Missing published seed");
  }

  // The two final records must agree on the new position. Rebuild each
  // complete record from the decision and the checked source bytes.
  const auto cut = peer::Reader(std::string_view(*done).substr(done->size() - 16)).Position();
  const auto old = source.view.snapshot.position;
  const auto digest = Hash(*source.record);
  const auto expected = [&](const char* phase, raft::LogPosition position = {}) {
    return Marker(phase, owner.Authority(), digest, old, position);
  };
  if (!cut.term || !cut.index || Read(root, kIntent) != expected(kIntent) ||
      Read(root, kStarted) != expected(kStarted) || Read(root, kReady) != expected(kReady, cut) ||
      *done != expected(kDone, cut)) {
    throw std::runtime_error("Inconsistent seed publication");
  }
  return {{source.view.group, old, owner.Decision().group, cut}, Hash(source.view.state)};
}

void Seed::Begin(Mode mode) {
  Enter(Step::kSource);
  const auto& root = claim_.Root();
  const auto intent = Read(root, kIntent);
  const auto started = Read(root, kStarted);
  const auto ready = Read(root, kReady);
  const auto done = Read(root, kDone);
  const bool building = Directory(root / kStage);
  published_ = Directory(root / kSeed);

  if (mode == Mode::kCreate) {
    if (intent || started || ready || done || building || published_) throw std::runtime_error("Occupied seed target");
  } else if (intent != Mark(kIntent) || (started && *started != Mark(kStarted)) ||
             (started && !building && !published_) || (building && published_) || (ready && !started) ||
             (published_ && !ready) || (done && !published_)) {
    throw std::runtime_error("Incomplete or conflicting seed records");
  }

  // Charge the private image, opening entry, markers, directory growth
  // and rounded files. The verified source already occupies this volume.
  claim_.Reserve(request_.budget, (ready ? 0 : peer::kImage) + (1 << 20), 64);
  if (mode == Mode::kCreate) Save(root, kIntent, Mark(kIntent));
  step_ = Step::kBuild;
}

std::unique_ptr<peer::Endpoint> Seed::Open(bool create) const {
  const auto path = claim_.Root() / (published_ ? kSeed : kStage);
  raft::ReplicaConfig config{request_.group, request_.peer, {{request_.peer}, {}}};
  auto voter =
      std::make_unique<peer::Endpoint>(config, raft::DriverOptions{}, path.string(), create, request_.format, 0);
  if (!Alone(voter->config().initial_voters, request_.peer)) throw std::runtime_error("Wrong seed identity");
  return voter;
}

void Seed::RequireImage(const peer::Candidate& image) const {
  if (image.download || !Alone(image.snapshot.voters, request_.peer) || image.State() != source_.view.state) {
    throw std::runtime_error("Wrong application or voters in the seed image");
  }
}

void Seed::RequireOwner() const {
  const auto& root = claim_.Root();
  if (Read(root, kIntent) != Mark(kIntent) || Read(root, kStarted) != Mark(kStarted) ||
      Directory(root / kStage) == published_ || Directory(root / kSeed) != published_) {
    throw std::runtime_error("Seed ownership changed");
  }
}

void Seed::Build() {
  Enter(Step::kBuild);
  const auto& root = claim_.Root();
  const auto path = root / (published_ ? kSeed : kStage);
  const bool create = !Read(root, kStarted);
  if (create) {
    if (published_ || Read(root, kIntent) != Mark(kIntent)) throw std::runtime_error("Missing seed intent");
    if (!Directory(path) && mkdirat(claim_.lease_.Get(), kStage, 0700)) throw std::system_error(storage::SysError());
    if (!fs::is_empty(path)) throw std::runtime_error("Occupied seed directory");
    CheckDriver(storage::SyncDirectory(claim_.lease_.Get()));

    // Only this transition can create a voter. If power fails during
    // store creation, resume must reopen it or stop for inspection.
    Save(root, kStarted, Mark(kStarted));
  }

  RequireOwner();
  auto voter = Open(create);
  if (const auto* image = voter->Pending()) {
    RequireImage(*image);
  } else {
    if (published_ || Read(root, kReady)) throw std::runtime_error("Missing completed seed image");
    Bootstrap(*voter, source_.view.state);
  }
  step_ = Step::kReopen;
}

std::string_view Seed::Reopen() {
  Enter(Step::kReopen);
  RequireOwner();
  voter_ = Open(false);
  const auto* image = voter_->Pending();
  if (!image) throw std::runtime_error("Missing seed snapshot");
  RequireImage(*image);

  const auto& root = claim_.Root();
  const auto cut = image->snapshot.position;
  const auto ready = Read(root, kReady);
  const auto done = Read(root, kDone);
  if ((ready && *ready != Mark(kReady, cut)) || (published_ && !ready) || (done && *done != Mark(kDone, cut))) {
    throw std::runtime_error("Changed seed cut");
  }
  step_ = Step::kPublish;
  return image->State();
}

SeedReceipt Seed::Publish() {
  Enter(Step::kPublish);
  RequireOwner();
  const auto cut = voter_->Pending()->snapshot.position;
  const auto reply = voter_->Prepared(0, voter_->Pending()->ticket);
  const auto updates = voter_->TakeUpdates();
  const auto view = Isolated(*voter_);
  if (!reply.empty() || updates.size() != 1 || updates.front().kind != peer::Update::Kind::kSnapshot ||
      !Same(updates.front().position, cut) || !Same(view.snapshot, cut) || !Same(view.last_log, cut) ||
      view.applied != cut.index || view.committed != cut.index) {
    throw std::runtime_error("Seed did not reopen at the saved position");
  }

  const auto& root = claim_.Root();
  Save(root, kReady, Mark(kReady, cut));
  claim_.Check();
  if (!published_) {
    if (detail::PublishNew(claim_.lease_.Get(), kStage, kSeed) < 0) throw std::system_error(storage::SysError());
    CheckDriver(storage::SyncDirectory(claim_.lease_.Get()));
  }

  // The endpoint still owns the voter locks across the rename. A lost
  // reply can recover this same receipt without starting another election.
  Save(root, kDone, Mark(kDone, cut));
  voter_.reset();
  return {source_.view.group, source_.view.snapshot.position, request_.group, cut};
}

}  // namespace quorumkit::backup::recovery
