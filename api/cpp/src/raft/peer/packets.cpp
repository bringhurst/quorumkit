#include "dispatch.hpp"
#include "profile.hpp"
#include "transport.hpp"

namespace quorumkit::raft::peer {
namespace {

namespace wire = braft::detail;

// Send the whole image in one call. The driver decides whether
// to accept the image and when to publish, compact and load it.
protocol::SnapshotResponse Install(Driver& driver, TimeMs now, const protocol::Route& route, Reader input, Store& store,
                                   std::vector<Update>& updates) {
  if (input.Bytes() != route.group || input.Bytes() != route.from || input.Bytes() != route.to) {
    throw InvalidPacket();
  }

  const auto term = input.Number();
  const auto image = input.data;
  if (image.size() > kImage) {
    throw InvalidPacket();
  }

  const auto metadata = input.Snapshot();
  auto state = input.Bytes(kSnapshotState);
  input.End();

  SnapshotAdmission admission;
  CheckDriver(driver.BeginSnapshotInstall(now, {route, term, metadata}, [] { return std::error_code{}; }, admission));
  if (auto* done = std::get_if<protocol::SnapshotResponse>(&admission)) {
    return *done;
  }

  // Leave room for the application event before publishing the image.
  updates.reserve(updates.size() + 1);
  StagedInstall stage{
      .verify = [](const auto&) { return std::error_code{}; },
      .actions = {.publish = [&] { return store.Publish(image); },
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
    const auto image = store.Image();
    if (image.empty() || out.data.size() > kInstallHeader || image.size() > kImage) {
      throw InvalidPacket();
    }
    out.data += image;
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
                    std::vector<Update>& updates, bool snapshots) {
  const auto method = static_cast<braft::RpcMethod>(input.Byte());
  braft::RpcPacket reply;

  if (method == braft::RpcMethod::kInstallSnapshot) {
    if (!snapshots) {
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
