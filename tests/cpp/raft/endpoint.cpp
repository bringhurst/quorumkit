#include "endpoint.hpp"

#include <zlib.h>

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "profile.hpp"
#include "quorumkit/braft/message.hpp"

// The front desk (B) saved the edit. Can the ferry (C) answer for it?
// Check the sender before counting the reply. With the ferry offline,
// the leader needs B's own answer to commit (Raft, section 5.3).

namespace {

namespace fs = std::filesystem;
namespace raft = quorumkit::raft;
using raft::peer::Endpoint;
using raft::peer::Installations;
using raft::peer::Update;

bool Same(raft::LogPosition left, raft::LogPosition right) {
  return left.term == right.term && left.index == right.index;
}

raft::ReplicaView View(Endpoint& voter) {
  raft::ReplicaView view;
  assert(!voter.driver().GetView(view));
  return view;
}

raft::TimeMs Tick(Endpoint& voter) {
  const auto now = voter.driver().NextDeadline().value();
  assert(!voter.driver().Tick(now));
  return now;
}

// C is offline. End every call to C with a transport error.
raft::peer::Call ToB(Endpoint& a, raft::TimeMs now) {
  std::optional<raft::peer::Call> result;
  for (auto& call : a.TakeRequests()) {
    if (call.peer == "b") {
      assert(!result);
      result = std::move(call);
    } else {
      assert(call.peer == "c");
      assert(!a.Complete(now, "c", call.id, {}));
    }
  }

  return std::move(result.value());
}

void Exchange(Endpoint& a, Endpoint& b, raft::TimeMs now) {
  const auto call = ToB(a, now);
  const auto reply = b.Receive(now, "a", call.packet);
  assert(!a.Complete(now, "b", call.id, reply));
}

raft::TimeMs Elect(Endpoint& a, Endpoint& b) {
  auto now = Tick(a);
  const auto old = ToB(a, now);
  const auto late = b.Receive(now, "a", old.packet);
  a.Restart(now);

  now = Tick(a);
  const auto pre_vote = ToB(a, now);
  assert(pre_vote.id != old.id);
  assert(!a.Complete(now, "b", old.id, late));
  assert(a.TakeRequests().empty());

  const auto grant = b.Receive(now, "a", pre_vote.packet);
  assert(!a.Complete(now, "b", pre_vote.id, grant));
  const auto vote = ToB(a, now);
  const auto before = View(b).term;
  try {
    b.Receive(now, "c", vote.packet);
    assert(false);
  } catch (const std::system_error& e) {
    assert(e.code() == std::errc::invalid_argument);
  }
  assert(View(b).term == before);

  const auto yes = b.Receive(now, "a", vote.packet);
  assert(View(b).term > before);
  assert(!a.Complete(now, "b", vote.id, yes));
  Exchange(a, b, now);
  assert(View(a).leader_ready);
  return now;
}

void Corrections(const fs::path& root) {
  const raft::VoterConfiguration voters{{"a", "b", "c"}, {}};
  Endpoint a({"registry", "a", voters}, {}, root / "a", true, "sign/1", 0);
  Endpoint b({"registry", "b", voters}, {}, root / "b", true, "sign/1", 0);
  auto now = Elect(a, b);

  const std::string edit("A\0B", 3);
  raft::LogPosition position;
  assert(!a.driver().Submit(now, View(a).term, edit, position));
  assert(a.TakeUpdates().empty());

  const auto append = ToB(a, now);
  const auto saved = b.Receive(now, "a", append.packet);
  assert(a.Complete(now, "c", append.id, saved) == std::errc::invalid_argument);
  assert(a.TakeUpdates().empty());
  assert(b.TakeUpdates().empty());

  assert(!a.Complete(now, "b", append.id, saved));
  const auto changes = a.TakeUpdates();
  assert(changes.size() == 1 && changes.front().kind == Update::Kind::kCommand);
  assert(Same(changes.front().position, position) && changes.front().data == edit);
  assert(!a.Complete(now, "b", append.id, saved));
  assert(a.TakeUpdates().empty());

  // B has the entry. It needs a new message from A to learn the commit.
  b.Restart(now);
  assert(b.TakeUpdates().empty());
  now = Tick(a);
  Exchange(a, b, now);
  const auto replay = b.TakeUpdates();
  assert(replay.size() == 1 && replay.front().data == edit);
  assert(Same(replay.front().position, position));
  assert(!b.SaveSnapshot(now, "paid"));
}

// Check the roster and state limits even when the checksum is valid.
void FinishImage(raft::peer::Writer& packet, size_t start) {
  const auto body = std::string_view(packet.data).substr(start);
  const auto sum = crc32_z(0, reinterpret_cast<const Bytef*>(body.data()), body.size());
  for (int shift = 24; shift >= 0; shift -= 8) {
    packet.Byte(sum >> shift);
  }
}

// A joint cut can have the same name on both lists. A name repeated
// within either list would give two seats to the same voter.
void SnapshotVoters(const fs::path& path) {
  const std::string group(256, 'g');
  const std::string local(256, 'a');
  const std::string remote(256, 'b');
  std::vector<std::string> voters{local, remote};
  for (int i = 2; i < 512; ++i) {
    auto id = std::to_string(i);
    id.resize(256, 'x');
    voters.push_back(std::move(id));
  }

  // Build the fields without the roster encoder so it cannot fix or
  // reject the bad lists before the receiver sees them.
  const auto offer = [&](const std::vector<std::string>& current, const std::vector<std::string>& old,
                         uint64_t term = 3) {
    raft::peer::Writer out;
    out.Byte(static_cast<uint8_t>(quorumkit::braft::RpcMethod::kInstallSnapshot));
    out.Bytes(group);
    out.Bytes(remote);
    out.Bytes(local);
    out.Long(term);
    const auto start = out.data.size();
    out.data.append("QKRI\1");
    out.Bytes(group);
    out.Bytes("sign/1");
    out.Long(term);
    out.Long(2);
    for (const auto* rows : {&current, &old}) {
      out.Count(rows->size());
      for (const auto& name : *rows) {
        out.Bytes(name);
      }
    }
    out.Bytes("7");
    FinishImage(out, start);
    return out.data;
  };

  // Invalid bootstrap names cannot leave a half-created voter.
  try {
    Endpoint bad({group, local, {{local, local}, {}}}, {}, path, true, "sign/1", 0);
    assert(false);
  } catch (const raft::peer::InvalidPacket&) {
    assert(!fs::exists(path));
  }

  Endpoint a({group, local, {}}, {}, path, true, "sign/1", 0);
  const auto before = View(a);
  const auto reject = [&](const std::string& packet) {
    try {
      a.Receive(1, remote, packet);
      assert(false);
    } catch (const raft::peer::InvalidPacket&) {
      assert(View(a).term == before.term && View(a).snapshot.index == 0);
      assert(a.TakeUpdates().empty());
    }
  };
  reject(offer({}, {local}));
  auto tooMany = voters;
  tooMany.push_back("extra");
  for (const auto& invalid : std::vector<std::vector<std::string>>{
           {local, local}, {""}, {std::string("a\0b", 3)}, {local + "x"}, {"\xc3"}, tooMany}) {
    reject(offer(invalid, {remote}));
    reject(offer({remote}, invalid));
  }

  const auto packet = offer(voters, voters);
  // Route, term, magic, version, group, format, position, two voter lists,
  // state count, one byte of state and the checksum.
  assert(packet.size() == 1 + 3 * 260 + 8 + 5 + 260 + 10 + 16 + 2 * (4 + 512 * 260) + 4 + 1 + 4);
  auto damaged = packet;
  damaged[damaged.size() - 5] ^= 1;
  reject(damaged);
  assert(!a.Installs().offers && !a.Installs().image_bytes);

  // A failed decoder can close at this point. A higher term survives
  // the restart. No image, application callback or success can escape.
  assert(a.Receive(1, remote, packet).empty());
  assert(a.Pending() && a.Pending()->State() == "7");
  const auto old = a.Pending()->ticket;
  assert(a.Installs().offers == 1 && a.Installs().outcome == Installations::Outcome::kChecking);
  assert(!a.Installs().validated && !a.Installs().published && !a.Installs().ready);
  assert(!fs::exists(path / "quorumkit" / "image") && a.TakeUpdates().empty());
  a.Restart(2);
  assert(!a.Installs().offers && a.Installs().outcome == Installations::Outcome::kNone);
  assert(View(a).term == 3 && View(a).snapshot.index == 0);
  assert(a.Receive(3, remote, packet).empty());
  const auto current = a.Pending()->ticket;
  assert(current != old);
  try {
    a.Prepared(3, old);
    assert(false);
  } catch (const raft::peer::InvalidPacket&) {
    assert(a.Pending()->ticket == current && !a.Installs().validated);
  }

  assert(a.Pending()->State() == "7");
  assert(!a.Prepared(3, current).empty());
  const auto ready = a.Installs();
  assert(ready.offers == 1 && ready.validated == 1 && ready.published == 1 && ready.ready == 1);
  assert(ready.image_bytes == packet.size() - (1 + 3 * 260 + 8));
  assert(ready.outcome == Installations::Outcome::kReady &&
         ready.publication == Installations::Publication::kPublished);
  assert(ready.edits.suffix == raft::InstallProgress::Suffix::kDiscard && ready.edits.cut.index == 2);
  assert(a.TakeUpdates().at(0).kind == Update::Kind::kSnapshot);

  // Lose the reply. The covered offer and an old leader's offer each
  // get one answer. Neither can queue another image or edit the log.
  assert(!a.Receive(4, remote, packet).empty());
  const auto retry = a.Installs();
  assert(retry.offers == 2 && retry.covered == 1 && retry.outcome == Installations::Outcome::kCovered);
  assert(retry.image_bytes == 2 * ready.image_bytes && retry.validated == 1 && retry.published == 1 &&
         retry.ready == 1);
  assert(!a.Receive(4, remote, offer(voters, voters, 2)).empty());
  const auto old_leader = a.Installs();
  assert(old_leader.offers == 3 && old_leader.refused == 1 && old_leader.outcome == Installations::Outcome::kRefused);
  assert(old_leader.latest.term == 2 && old_leader.edits.cut.term == 3 && old_leader.ready == 1);
  assert(!a.Pending() && a.TakeUpdates().empty());

  a.Restart(4);
  assert(a.Pending() && !a.Pending()->download && a.Pending()->State() == "7");
  assert(a.Prepared(4, a.Pending()->ticket).empty());
  assert(!a.Installs().offers && !a.Installs().published && !a.Installs().ready);
  assert(View(a).voters.peers == voters && View(a).voters.old_peers == voters);
  assert(a.TakeUpdates().at(0).kind == Update::Kind::kSnapshot);
}

// Both bridges reach this endpoint. A rejected image must leave the
// previous cut and every later fee available for a learner.
void SnapshotSize(const fs::path& path) {
  constexpr size_t kLimit = 64 * 1024 * 1024;
  const raft::VoterConfiguration voters{{"a"}, {}};
  Endpoint a({"fees", "a", voters}, {}, path, true, "sum/1", 0);
  const auto now = Tick(a);
  const auto term = View(a).term;
  raft::LogPosition fee{};

  for (size_t size : {size_t{0}, size_t{1}, kLimit - 1, kLimit}) {
    assert(!a.driver().Submit(now, term, "7", fee));
    assert(a.TakeUpdates().size() == 1);
    assert(!a.SaveSnapshot(now, std::string(size, '7')));
    assert(Same(View(a).snapshot, fee));
    const auto saved = a.Saves().Latest().value();
    assert(saved.result == raft::peer::SaveResult::kSaved && Same(saved.cut, fee));
    assert(saved.state_bytes == size && saved.image_bytes == a.PinSnapshot(fee.index)->record->size());
  }

  const auto cut = fee;
  assert(!a.driver().Submit(now, term, "2", fee));
  assert(a.TakeUpdates().size() == 1);
  for (size_t size : {kLimit + 1, size_t{68 * 1024 * 1024}}) {
    assert(a.SaveSnapshot(now, std::string(size, '9')) == std::errc::message_size);
    assert(Same(View(a).snapshot, cut) && View(a).applied == fee.index);
    const auto refused = a.Saves().Latest().value();
    assert(refused.result == raft::peer::SaveResult::kTooLarge && refused.state_bytes == size);
    assert(!refused.cut.index && !refused.image_bytes && !refused.publish_ns);
  }

  assert(!a.driver().Submit(now, term, "1", fee));
  assert(fee.index == cut.index + 2 && a.TakeUpdates().size() == 1);
  assert(a.Saves().Take().count == 6);
  a.Restart(now);
  assert(!a.Saves().Latest() && !a.Saves().Take().count);
  assert(a.Pending() && a.Pending()->State() == std::string(kLimit, '7'));
  assert(a.Prepared(now, a.Pending()->ticket).empty());
  const auto restored = a.TakeUpdates();
  assert(restored.size() == 1 && Same(restored.front().position, cut));
  assert(restored.front().kind == Update::Kind::kSnapshot && restored.front().data.empty());
  Tick(a);
  const auto tail = a.TakeUpdates();
  assert(tail.size() == 2 && tail[0].data == "2" && tail[1].data == "1");
}

// An extra byte of state still fits in the transport packet. Check it
// before taking the sender's term or switching the log on the learner.
void OversizedState(const fs::path& path) {
  constexpr size_t kSize = 64 * 1024 * 1024 + 1;
  raft::peer::Writer packet;
  packet.Byte(static_cast<uint8_t>(quorumkit::braft::RpcMethod::kInstallSnapshot));
  packet.Bytes("fees");
  packet.Bytes("a");
  packet.Bytes("b");
  packet.Long(3);
  const auto start = packet.data.size();
  packet.data.append("QKRI\1");
  packet.Bytes("fees");
  packet.Bytes("sum/1");
  packet.Snapshot({.position = {3, 2}, .voters = {{"a"}, {}}});
  packet.Count(kSize);
  packet.data.append(kSize, '7');
  FinishImage(packet, start);
  assert(packet.data.size() < 68 * 1024 * 1024);

  const auto root = path / "quorumkit";
  {
    Endpoint b({"fees", "b", {}}, {}, path, true, "sum/1", 0);
    const auto before = View(b);
    try {
      b.Receive(1, "a", packet.data);
      assert(false);
    } catch (const raft::peer::InvalidPacket&) {
      assert(View(b).term == before.term && View(b).snapshot.index == 0);
      assert(b.TakeUpdates().empty() && !fs::exists(root / "image"));
    }
  }

  // The same state could come from an older writer. Preserve it on a
  // failed open. The outer file length and all inner lengths agree.
  const auto image = std::string_view(packet.data).substr(start);
  raft::peer::Writer prefix;
  prefix.Count(image.size());
  {
    std::ofstream file(root / "image", std::ios::binary);
    file << prefix.data << image;
    file.close();
    assert(file);
  }
  try {
    Endpoint b({"fees", "b", {}}, {}, path, false, "sum/1", 0);
    assert(false);
  } catch (const raft::peer::InvalidPacket&) {
    assert(fs::file_size(root / "image") == image.size() + 4);
  }
}

// C misses every offer. A and B keep charging fees. The third fee
// uses log space before A hears back from B, so count it at admission.
void WaitingBytes(const fs::path& root) {
  const raft::VoterConfiguration voters{{"a", "b", "c"}, {}};
  Endpoint a({"fees", "a", voters}, {}, root / "a", true, "book/1", 0);
  Endpoint b({"fees", "b", voters}, {}, root / "b", true, "book/1", 0);
  const auto now = Elect(a, b);
  const auto term = View(a).term;
  raft::LogPosition fee;
  assert(!a.driver().Submit(now, term, "7", fee));
  Exchange(a, b, now);
  assert(a.TakeUpdates().at(0).data == "7");
  assert(!a.SaveSnapshot(now, "7"));

  assert(!a.driver().Submit(now, term, "2", fee));
  Exchange(a, b, now);
  assert(a.TakeUpdates().at(0).data == "2");
  const raft::peer::CapturePool pool({1, 1 << 20, 1 << 20, 4096});
  raft::peer::CaptureRequest request{
      {.max_log_bytes = 25}, raft::SnapshotCheck::kRoutine, {8, 256, 4096, 4096}, 0, now + 100, 1 << 20};
  request.grace = {50, 50};
  const auto check = [&] { return a.ReserveCapture(pool, now, request); };
  assert(std::get<raft::peer::Deferred>(check()).retry_ms == now + 50);

  request.check = raft::SnapshotCheck::kManual;
  auto earlier = std::get<raft::peer::CaptureLease>(check());
  request.check = raft::SnapshotCheck::kRoutine;
  assert(!a.driver().Submit(now, term, "1", fee));
  assert(a.TakeUpdates().empty());

  // A queued offer names the old base. Neither the earlier worker nor
  // a new writer may replace the image before the packet owns its bytes.
  assert(a.PublishCapture(now, std::move(earlier), "9") == std::errc::operation_in_progress);
  assert(a.SaveSnapshot(now, "9") == std::errc::operation_in_progress);
  assert(std::get<raft::peer::Deferred>(check()).reason == raft::peer::Deferred::Reason::kRunning);
  assert(a.Saves().Take().count == 1 && View(a).snapshot.index == 2);

  // Drain the send queue before changing the base. Delay B's reply
  // so the new fee still needs the log when the writer takes its cut.
  const auto append = ToB(a, now);
  auto job = std::get<raft::peer::CaptureLease>(check());
  const auto& log = job.Plan().usage;
  assert(log.since_snapshot.bytes == 25 && log.waiting.bytes == 25);
  assert(log.applied == 3 && fee.index == 4);
  assert(!a.PublishCapture(now, std::move(job), "9"));
  assert(View(a).snapshot.index == 3);

  assert(!a.Complete(now, "b", append.id, b.Receive(now, "a", append.packet)));
  assert(a.TakeUpdates().at(0).data == "1");
  assert(View(a).applied == 4);
}

// A saves 7, applies 2 and adds B. Lose the install reply. Can B
// finish at 9 with one activation and one ordinary suffix append?
void ProtectSuffix(const fs::path& root, bool expire) {
  using namespace raft::peer;
  const raft::DriverOptions timing{.heartbeat_ms = 10};
  Endpoint a({"fees", "a", {{"a"}, {}}}, timing, root / "a", true, "book/1", 0);
  auto now = Tick(a);
  const auto term = View(a).term;
  raft::LogPosition fee;
  assert(!a.driver().Submit(now, term, "7", fee));
  assert(a.TakeUpdates().at(0).data == "7");
  assert(!a.SaveSnapshot(now, "7"));

  // A pauses new proposals while adding a voter. Apply the second
  // fee before starting the change and arm the policy during the copy.
  assert(!a.driver().Submit(now, term, "2", fee));
  assert(a.TakeUpdates().at(0).data == "2" && fee.index == 3);
  const auto until = now + 35;

  raft::MembershipRead read;
  raft::MembershipView current;
  assert(!a.driver().BeginMembershipRead(now, term, read));
  assert(!a.driver().CheckMembershipRead(read, current));
  const std::vector<std::string> names{"a", "b"};
  assert(!a.driver().ChangeVoters(now, current, names));
  Endpoint b({"fees", "b", {}}, timing, root / "b", true, "book/1", now);
  Exchange(a, b, now);
  now = Tick(a);
  const auto offer = ToB(a, now);
  assert(offer.kind == raft::RequestKind::kSnapshot);

  const CapturePool pool({1, 1 << 20, 1 << 20, 4096});
  CaptureRequest request{{.max_log_entries = 1, .max_age_ms = 35},
                         raft::SnapshotCheck::kRoutine,
                         {8, 256, 4096, 4096},
                         0,
                         now + 100,
                         1 << 20};
  const auto check = [&] { return a.ReserveCapture(pool, now, request); };
  const auto ready = [&] { return std::holds_alternative<CaptureLease>(check()); };
  assert(ready());  // The default leaves every routine trigger alone.
  request.grace = {50, 0};
  assert(std::get<Deferred>(check()).reason == Deferred::Reason::kInvalid);
  request.grace = {50, 26};
  const auto held = [&] {
    const auto result = std::get<Deferred>(check());
    assert(result.reason == Deferred::Reason::kReplay && result.retry_ms == until);
    assert(View(a).snapshot.index == 2 && a.Saves().Latest()->cut.index == 2);
  };
  held();

  // The file entry is a 24-byte header and one byte of command. Pressure
  // and a manual request can each bypass the delay without spending it.
  request.grace = {50, 25};
  assert(ready());
  request.grace = {50, 26};
  request.check = raft::SnapshotCheck::kPressure;
  assert(ready());
  request.check = raft::SnapshotCheck::kManual;
  assert(ready());
  request.check = raft::SnapshotCheck::kRoutine;

  assert(b.Receive(now, "a", offer.packet).empty());
  assert(b.Pending() && b.Pending()->State() == "7");
  assert(!b.Prepared(now, b.Pending()->ticket).empty());
  assert(b.TakeUpdates().at(0).position.index == 2);
  assert(!a.Complete(now, "b", offer.id, {}));
  now = Tick(a);
  const auto retry = ToB(a, now);
  assert(retry.kind == raft::RequestKind::kSnapshot);

  // Renew the capacity reading with a longer delay. Keep the first alarm.
  request.policy.max_age_ms.reset();
  request.grace = {100, 1024};
  held();

  if (expire) {
    now = until - 1;
    held();
    ++now;
    assert(!a.PublishCapture(now, std::get<CaptureLease>(check()), "9"));
    assert(View(a).snapshot.index == 3);
    return;
  }

  const auto reply = b.Receive(now, "a", retry.packet);
  assert(!reply.empty() && !b.Pending() && b.TakeUpdates().empty());
  assert(!a.Complete(now, "b", retry.id, reply));
  held();
  now = Tick(a);
  const auto suffix = ToB(a, now);
  assert(suffix.kind == raft::RequestKind::kAppend);
  assert(!a.Complete(now, "b", suffix.id, b.Receive(now, "a", suffix.packet)));
  const auto applied = b.TakeUpdates();
  assert(applied.size() == 1 && Same(applied.front().position, fee) && applied.front().data == "2");
  assert(now < until && ready());
}

// Get a refusal from each empty learner. The next heartbeat needs an
// offer. No offer can leave before the host collects its packet.
raft::TimeMs PrepareOffers(Endpoint& a, size_t size, const raft::DriverOptions& timing) {
  const auto now = Tick(a);
  const auto term = View(a).term;
  raft::LogPosition fee;
  assert(!a.driver().Submit(now, term, "7", fee));
  assert(a.TakeUpdates().at(0).data == "7");
  assert(!a.SaveSnapshot(now, std::string(size, '7')));

  raft::MembershipRead read;
  raft::MembershipView current;
  assert(!a.driver().BeginMembershipRead(now, term, read));
  assert(!a.driver().CheckMembershipRead(read, current));
  assert(!a.driver().ChangeVoters(now, current, {"a", "b", "ferry"}));
  const auto probes = a.TakeRequests();
  assert(probes.size() == 2);
  for (const auto& probe : probes) {
    Endpoint empty({a.config().group_id, probe.peer, {}}, timing, "", true, "book/1", now);
    assert(!a.Complete(now, probe.peer, probe.id, empty.Receive(now, "a", probe.packet)));
  }
  return now;
}

// The two districts have the same voter names. Only one packet fits.
// Hide the waiting group's image to catch a read before reservation.
void ShareOffers(const fs::path& root) {
  using namespace raft::peer;
  constexpr size_t burst = kInstallHeader + kImage;
  const OfferPool pool({1, kImage + 2 * burst, 2, 100}, OfferPool::Clock::kSharedTicks);
  const raft::DriverOptions timing{.election_jitter_ms = 0, .heartbeat_ms = 10, .write_during_catchup = true};
  Endpoint north({"book", "a", {{"a"}, {}}}, timing, "", true, "book/1", 0);
  Endpoint south({"fees", "a", {{"a"}, {}}}, timing, root, true, "book/1", 0);
  north.ShareTransfers(pool);
  north.PaceTransfers({1000000, burst});
  south.PaceTransfers({1, burst});
  south.ShareTransfers(pool);
  try {
    south.ShareTransfers(pool);
    assert(false);
  } catch (const std::invalid_argument&) {
  }

  constexpr size_t size = 36 * 1024 * 1024;
  const auto start = PrepareOffers(north, 1, timing);
  assert(PrepareOffers(south, size, timing) == start);
  auto now = Tick(north);
  assert(north.Offers().encoded == 0 && pool.Usage()->bytes == 61 + 2 * 88);
  const auto image = root / "quorumkit" / "image";
  const auto hidden = root / "hidden";
  fs::rename(image, hidden);
  assert(Tick(south) == now && south.TakeRequests().empty());
  assert(south.TransferWait()->reason == Deferred::Reason::kFull);
  assert(pool.Usage()->waiting == 1 && !south.Offers().encoded);

  // Losing the call does not release the transport's packet. The
  // current quorum can still charge another fee while both copies wait.
  auto first = north.TakeRequests();
  assert(first.size() == 1 && first.front().peer == "b");
  assert(!north.Complete(now, "b", first.front().id, {}));
  assert(pool.Usage()->jobs == 1);
  raft::LogPosition fee;
  assert(!south.driver().Submit(now, View(south).term, "2", fee));
  assert(south.TakeUpdates().at(0).data == "2" && south.TakeRequests().empty());
  assert(!south.driver().CheckApplied("fees", fee));

  // North asks first. South has waited longer. Neither failed check
  // can have spent the rate credit for the large packet.
  first.clear();
  assert(pool.Usage()->jobs == 0);
  now = Tick(north);
  assert(north.TakeRequests().empty() && pool.Usage()->waiting == 2);
  fs::rename(hidden, image);
  assert(Tick(south) == now);
  assert(pool.Usage()->bytes == size + 60 + 2 * (size + 87));
  auto next = south.TakeRequests();
  assert(next.size() == 1 && next.front().peer == "b" && !south.TransferWait());
  const auto ticket = next.front().id;
  next.clear();
  assert(south.Complete(now, "ferry", ticket, {}) == std::errc::invalid_argument);
  assert(pool.Usage()->jobs == 1 && !south.Offers().paced);
  assert(!south.Complete(now, "b", ticket, {}) && pool.Usage()->jobs == 0);

  // A restart discards an unencoded offer. No transport call exists
  // to return its ticket. The new open starts without a pool.
  now = Tick(north);
  assert(pool.Usage()->jobs == 1 && !pool.Usage()->waiting);
  north.Restart(now);
  assert(pool.Usage()->jobs == 0 && north.Pending());
  assert(north.Prepared(now, north.Pending()->ticket).empty());
  assert(north.TakeUpdates().at(0).kind == Update::Kind::kSnapshot);
  north.ShareTransfers(pool);
}

// B receives a newer term while another district owns the single
// incoming slot. It must save the term even though it refuses the image.
void ShareInstalls(const fs::path& root) {
  using namespace raft::peer;
  const OfferPool pool({1, 204 << 20, 2, 100}, OfferPool::Clock::kSharedTicks);
  const raft::DriverOptions timing{.election_jitter_ms = 0, .heartbeat_ms = 10};
  Endpoint north({"book", "a", {{"a"}, {}}}, timing, "", true, "book/1", 0);
  Endpoint south({"fees", "a", {{"a"}, {}}}, timing, "", true, "book/1", 0);
  Endpoint one({"book", "b", {}}, timing, root / "north", true, "book/1", 0);
  Endpoint two({"fees", "b", {}}, timing, root / "south", true, "book/1", 0);
  one.ShareInstalls(pool);
  two.ShareInstalls(pool);
  try {
    north.ShareTransfers(pool);
    assert(false);
  } catch (const std::invalid_argument&) {
    assert(pool.Usage()->jobs == 0);
  }

  PrepareOffers(north, 1, timing);
  PrepareOffers(south, 1, timing);
  const auto now = Tick(north);
  assert(Tick(south) == now);
  const auto first = ToB(north, now);
  const auto second = ToB(south, now);
  assert(first.packet.size() == 88 && second.packet.size() == 88);
  assert(one.Receive(now, "a", first.packet).empty());
  assert(one.Pending() && pool.Usage()->bytes == 61 + 2 * 88);

  const auto reply = two.Receive(now, "a", second.packet);
  assert(!reply.empty() && !two.Pending() && two.TakeUpdates().empty());
  assert(two.Installs().refused == 1 && !two.Installs().validated && !two.Installs().published);
  assert(!View(two).snapshot.index && View(two).term == View(south).term);
  assert(!south.Complete(now, "b", second.id, reply));
  assert(!fs::exists(root / "south/quorumkit/image"));
  assert(pool.Usage()->jobs == 1 && pool.Usage()->waiting == 1);
  two.Restart(now);
  assert(View(two).term == View(south).term && pool.Usage()->waiting == 0);
  two.ShareInstalls(pool);

  // One valid ticket frees the reservation after publication. A
  // repeated offer to this voter needs no free slot and no activation.
  assert(!one.Prepared(now, one.Pending()->ticket).empty());
  assert(one.TakeUpdates().at(0).kind == Update::Kind::kSnapshot);
  assert(pool.Usage()->jobs == 0);
  assert(two.Receive(now, "a", second.packet).empty());
  const auto old = two.Pending()->ticket;
  assert(!one.Receive(now, "a", first.packet).empty());
  assert(one.Installs().covered == 1 && one.TakeUpdates().empty());
  assert(pool.Usage()->jobs == 1 && !pool.Usage()->waiting);

  // A crash during preparation frees the private copy. Reopen and
  // retry the same packet. Only the new decoder can finish this call.
  two.Restart(now);
  assert(!two.Pending() && !View(two).snapshot.index && !pool.Usage()->jobs);
  two.ShareInstalls(pool);
  assert(two.Receive(now, "a", second.packet).empty());
  assert(two.Pending()->ticket != old && two.Pending()->State() == "7");
  try {
    two.Prepared(now, old);
    assert(false);
  } catch (const InvalidPacket&) {
    assert(pool.Usage()->jobs == 1 && two.Pending());
  }
  assert(!two.Prepared(now, two.Pending()->ticket).empty());
  assert(two.TakeUpdates().at(0).position.index == 2 && two.Installs().published == 1);
  assert(!pool.Usage()->bytes && pool.Usage()->peak_jobs == 1);
}

// Give B and the ferry a shared burst. Fail the first send and take
// the file away. No retry may read it or spend the next ticket early.
void PaceOffers(const fs::path& root) {
  using namespace raft::peer;
  constexpr size_t burst = kInstallHeader + kImage;
  constexpr size_t size = 36 * 1024 * 1024;
  const raft::DriverOptions timing{.heartbeat_ms = 10, .voter_catchup_timeout_ms = 30000};
  Endpoint a({"fees", "a", {{"a"}, {}}}, timing, root, true, "book/1", 0);
  const auto reject = [&](ByteRate rate) {
    try {
      a.PaceTransfers(rate);
      assert(false);
    } catch (const std::invalid_argument&) {
      assert(!a.TransferWait());
    }
  };
  reject({0, burst});
  reject({1000000, burst - 1});
  a.PaceTransfers({1000000, burst});
  reject({1000000, burst});

  PrepareOffers(a, size, timing);
  const auto now = Tick(a);
  uint64_t ticket;
  {
    const auto first = a.TakeRequests();
    assert(first.size() == 1 && first.front().peer == "b" && first.front().packet.size() == size + 87);
    ticket = first.front().id;
    assert(!a.Complete(now, "b", ticket, {}));
  }

  // The ferry's name costs four more bytes than B's. One millisecond
  // replenishes 1,000 bytes. Cancellation never refunds the first send.
  const auto due = now + (2 * size + 87 + 91 - burst + 999) / 1000;
  const auto image = root / "quorumkit" / "image";
  const auto hidden = root / "hidden";
  fs::rename(image, hidden);
  for (auto tick : {now + 10, due - 10}) {
    assert(!a.driver().Tick(tick));
    assert(a.TakeRequests().empty());
    assert(a.TransferWait()->reason == Deferred::Reason::kRate && a.TransferWait()->retry_ms == due);
    for (const auto& peer : View(a).replication) assert(!peer.installing_snapshot);
  }
  fs::rename(hidden, image);

  assert(!a.driver().Tick(due));
  const auto next = a.TakeRequests();
  assert(!a.TransferWait() && next.size() == 1);
  assert(next.front().id == ticket + 1 && next.front().peer == "ferry");
  assert(next.front().packet.size() == size + 91);
  const auto traffic = a.Offers();
  assert(traffic.encoded == 2 && traffic.paced == 2 && !traffic.retries && !traffic.retry_bytes);
  assert(traffic.bytes == 2 * size + 87 + 91 && traffic.peak == size + 91);
  assert(traffic.outstanding == 1 && traffic.no_reply == 1 && !traffic.replies);
  assert(!a.Complete(due, "ferry", next.front().id, {}));
  assert(!a.Offers().outstanding && a.Offers().no_reply == 2 && !a.Offers().saturated);
}

// Several empty learners ask for the same prefix. Measure actual packet
// bytes before the transport has any opportunity to refuse a send.
void PendingOffers(size_t learners) {
  const raft::DriverOptions timing{.heartbeat_ms = 10, .voter_catchup_timeout_ms = 120000};
  Endpoint a({"fees", "a", {{"a"}, {}}}, timing, "", true, "book/1", 0);
  auto now = Tick(a);
  const auto term = View(a).term;
  raft::LogPosition fee;
  assert(!a.driver().Submit(now, term, "7", fee));
  const auto applied = a.TakeUpdates();
  assert(applied.size() == 1 && applied.front().data == "7");
  constexpr size_t bytes = 1024 * 1024;
  assert(!a.SaveSnapshot(now, std::string(bytes, '7')));

  raft::MembershipRead read;
  raft::MembershipView current;
  assert(!a.driver().BeginMembershipRead(now, term, read));
  assert(!a.driver().CheckMembershipRead(read, current));
  std::vector<std::string> names{"a"};
  for (size_t i = 0; i < learners; ++i) {
    names.push_back("b" + std::to_string(i));
  }
  std::ranges::sort(names);
  assert(!a.driver().ChangeVoters(now, current, names));
  const auto probes = a.TakeRequests();
  assert(probes.size() == learners);
  for (const auto& probe : probes) {
    assert(probe.kind == raft::RequestKind::kAppend);
    Endpoint empty({"fees", probe.peer, {}}, timing, "", true, "book/1", now);
    const auto response = empty.Receive(now, "a", probe.packet);
    assert(!a.Complete(now, probe.peer, probe.id, response));
  }

  // Leave each offer in flight through another heartbeat. Lose its reply
  // and check that the next learner gets a turn before the first retry.
  for (size_t turn = 0; turn <= learners; ++turn) {
    now = Tick(a);
    const auto calls = a.TakeRequests();
    size_t total = 0;
    for (const auto& call : calls) {
      assert(call.kind == raft::RequestKind::kSnapshot);
      total += call.packet.size();
    }
    if (turn == 0) {
      std::fprintf(stderr, "learners=%zu offers=%zu bytes=%zu\n", learners, calls.size(), total);
    }
    assert(calls.size() == 1);
    const auto& call = calls.front();
    // Route and term take 26 bytes plus the destination. The checked
    // image adds 60 bytes to this one-voter book, including its checksum.
    assert(total == bytes + 86 + call.peer.size());
    assert(call.peer == names[1 + turn % learners]);
    // Only the final destination has seen this cut before. A heartbeat
    // during the outstanding call cannot count another offer.
    const auto seen = a.Offers();
    assert(seen.encoded == turn + 1 && seen.outstanding == 1 && seen.no_reply == turn);
    assert(seen.retries == (turn == learners ? 1u : 0u));
    assert(seen.retry_bytes == (turn == learners ? total : 0));
    assert(Same(seen.latest, fee));

    now = Tick(a);
    assert(a.TakeRequests().empty());
    assert(!a.Complete(now, call.peer, call.id, {}));
    assert(!a.Offers().outstanding && a.Offers().encoded == seen.encoded);
  }
}

void Saturate() {
  raft::peer::Transfers traffic;
  traffic.Encoded({1, 2}, UINT64_MAX, true);
  assert(!traffic.saturated && traffic.outstanding == 1);
  traffic.Completed(false);
  traffic.Encoded({1, 2}, 1, true);
  assert(traffic.saturated && traffic.bytes == UINT64_MAX && traffic.retry_bytes == UINT64_MAX);
  assert(traffic.encoded == 2 && traffic.retries == 2 && traffic.outstanding == 1);
}

void Reopen(const fs::path& path) {
  Endpoint b({"registry", "b", {}}, {}, path, false, "sign/1", 0);
  assert(b.Pending() && b.Pending()->State() == "paid");
  assert(b.Prepared(0, b.Pending()->ticket).empty());
  const auto recovered = b.TakeUpdates();
  assert(recovered.size() == 1 && recovered.front().kind == Update::Kind::kSnapshot);
  assert(recovered.front().data.empty());
  assert(Same(recovered.front().position, View(b).snapshot));
  assert(View(b).voters.peers.size() == 3);
}

}  // namespace

int main() {
  auto path = (fs::temp_directory_path() / "qk-peer.XXXXXX").string();
  assert(mkdtemp(path.data()));

  for (size_t learners : {1, 4, 16, 100}) {
    PendingOffers(learners);
  }
  Corrections(path);
  Reopen(fs::path(path) / "b");
  Saturate();
  PaceOffers(fs::path(path) / "pacing");
  ShareOffers(fs::path(path) / "sharing");
  ShareInstalls(fs::path(path) / "receiving");
  WaitingBytes(fs::path(path) / "waiting");
  ProtectSuffix(fs::path(path) / "caught-up", false);
  ProtectSuffix(fs::path(path) / "expired", true);
  SnapshotVoters(fs::path(path) / "roster");
  SnapshotSize(fs::path(path) / "size");
  OversizedState(fs::path(path) / "large");
  fs::remove_all(path);
}
