#include "../../instance.hpp"
#include "dispatch.hpp"
#include "image.hpp"
#include "profile.hpp"
#include "transport.hpp"

namespace quorumkit::raft::peer {
namespace {

namespace wire = braft::detail;

bool Matches(const SnapshotMetadata& left, const SnapshotMetadata& right) {
  return left.position.term == right.position.term && left.position.index == right.position.index &&
         left.voters.peers == right.voters.peers && left.voters.old_peers == right.voters.old_peers;
}

// Send the whole image in one call. The driver decides whether
// to accept the image and when to publish, compact and load it.
std::optional<protocol::SnapshotResponse> Offer(Driver& driver, TimeMs now, const protocol::Route& route, Reader input,
                                                const Store& store, std::optional<Candidate>& candidate) {
  if (input.Name() != route.group || input.Name() != route.from || input.Name() != route.to) {
    throw InvalidPacket();
  }

  const auto term = input.Number();
  auto image = ReadImage(input.data);
  if (image.group != route.group || image.format != store.Format()) {
    throw InvalidPacket();
  }

  const auto& metadata = image.snapshot;
  SnapshotAdmission admission;
  CheckDriver(driver.BeginSnapshotInstall(now, {route, term, metadata}, [] { return std::error_code{}; }, admission));
  if (auto* done = std::get_if<protocol::SnapshotResponse>(&admission)) {
    return *done;
  }

  // The transport can reuse its request after this event. Rebase the
  // state view onto our own immutable copy before the callback runs.
  const auto offset = static_cast<size_t>(image.state.data() - input.data.data());
  auto record = std::make_shared<const std::string>(input.data);
  const auto state = std::string_view(*record).substr(offset, image.state.size());
  candidate.emplace(
      Candidate{NewInstance(), std::get<uint64_t>(admission), std::move(image.snapshot), std::move(record), state});
  return std::nullopt;
}

}  // namespace

std::string Install(Driver& driver, TimeMs now, Store& store, const Candidate& candidate,
                    std::vector<Update>& updates) {
  // Leave room for the application event before publishing the image.
  updates.reserve(updates.size() + 1);
  const auto& metadata = candidate.snapshot;
  StagedInstall stage{.verify =
                          [&](const auto& expected) {
                            return Matches(expected, metadata) ? std::error_code{}
                                                               : std::make_error_code(std::errc::invalid_argument);
                          },
                      .actions = {.publish = [&] { return store.Publish(*candidate.record); },
                                  .load =
                                      [&] {
                                        updates.push_back({Update::Kind::kSnapshot, metadata.position, {}});
                                        return std::error_code{};
                                      }}};

  protocol::SnapshotResponse result;
  CheckDriver(driver.CompleteSnapshotInstall(now, candidate.download.value(), &stage, result));
  braft::RpcPacket reply;
  CheckDriver(wire::EncodeSnapshotReply(result, reply));
  return std::move(reply.body);
}

std::string Encode(const OutboundRequest& request, const Store& store) {
  Writer out;
  if (request.token.kind == RequestKind::kSnapshot) {
    const auto& snapshot = std::get<protocol::SnapshotRequest>(request.request);
    out.Byte(static_cast<uint8_t>(braft::RpcMethod::kInstallSnapshot));
    out.Bytes(snapshot.route.group);
    out.Bytes(snapshot.route.from);
    out.Bytes(snapshot.route.to);
    out.Long(snapshot.term);

    // Keep this generation alive until the packet owns all of its bytes.
    const auto image = store.Pin();
    if (out.data.size() > kInstallHeader || !image || image->view.group != snapshot.route.group ||
        !Matches(image->view.snapshot, snapshot.snapshot)) {
      throw InvalidPacket();
    }

    out.data += *image->record;
  } else {
    braft::RpcMethod method;
    braft::RpcPacket packet;
    CheckDriver(wire::EncodePacket(request, method, packet));

    out.Byte(static_cast<uint8_t>(method));
    out.Bytes(packet.body);
    out.data += packet.attachment;
  }

  return std::move(out.data);
}

std::string Receive(Driver& driver, TimeMs now, const protocol::Route& route, Reader input, const Store& store,
                    std::optional<Candidate>& candidate) {
  const auto method = static_cast<braft::RpcMethod>(input.Byte());
  braft::RpcPacket reply;

  if (method == braft::RpcMethod::kInstallSnapshot) {
    if (store.Format().empty()) {
      throw InvalidPacket();
    }

    auto result = Offer(driver, now, route, input, store, candidate);
    if (!result) {
      return {};
    }
    CheckDriver(wire::EncodeSnapshotReply(*result, reply));
  } else {
    const braft::RpcPacket request{input.Bytes(), std::string(input.data)};
    CheckDriver(wire::ReceivePacket(driver, now, method, request, reply, {}, route.from));
  }

  return std::move(reply.body);
}

Reply DecodeReply(RequestKind kind, Reader input) {
  Reply result;
  if (wire::DecodeReply(kind, {std::string(input.data), {}}, result)) {
    throw InvalidPacket();
  }

  return result;
}

}  // namespace quorumkit::raft::peer
