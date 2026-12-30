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
protocol::SnapshotResponse Install(Driver& driver, TimeMs now, const protocol::Route& route, Reader input, Store& store,
                                   std::vector<Update>& updates) {
  if (input.Name() != route.group || input.Name() != route.from || input.Name() != route.to) {
    throw InvalidPacket();
  }

  const auto term = input.Number();
  const auto image = ReadImage(input.data);
  if (image.group != route.group || image.format != store.Format()) {
    throw InvalidPacket();
  }

  const auto& metadata = image.snapshot;
  SnapshotAdmission admission;
  CheckDriver(driver.BeginSnapshotInstall(now, {route, term, metadata}, [] { return std::error_code{}; }, admission));
  if (auto* done = std::get_if<protocol::SnapshotResponse>(&admission)) {
    return *done;
  }

  // Leave room for the application event before publishing the image.
  updates.reserve(updates.size() + 1);
  std::string state(image.state);
  StagedInstall stage{
      .verify =
          [&](const auto& expected) {
            return Matches(expected, metadata) ? std::error_code{} : std::make_error_code(std::errc::invalid_argument);
          },
      .actions = {.publish = [&] { return store.Publish(input.data); },
                  .load =
                      [&] {
                        updates.push_back({Update::Kind::kSnapshot, metadata.position, std::move(state)});
                        return std::error_code{};
                      }}};

  protocol::SnapshotResponse result;
  CheckDriver(driver.CompleteSnapshotInstall(now, std::get<uint64_t>(admission), &stage, result));
  return result;
}

}  // namespace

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
    const auto bytes = store.Image();
    const auto image = ReadImage(bytes);
    if (out.data.size() > kInstallHeader || image.group != snapshot.route.group || image.format != store.Format() ||
        !Matches(image.snapshot, snapshot.snapshot)) {
      throw InvalidPacket();
    }

    out.data += bytes;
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

std::string Receive(Driver& driver, TimeMs now, const protocol::Route& route, Reader input, Store& store,
                    std::vector<Update>& updates) {
  const auto method = static_cast<braft::RpcMethod>(input.Byte());
  braft::RpcPacket reply;

  if (method == braft::RpcMethod::kInstallSnapshot) {
    if (store.Format().empty()) {
      throw InvalidPacket();
    }

    CheckDriver(wire::EncodeSnapshotReply(Install(driver, now, route, input, store, updates), reply));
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
