#include "dispatch.hpp"
#include "transport.hpp"

namespace quorumkit::raft::java {
namespace {

namespace wire = braft::detail;

// Java sends the whole image in one call. The driver still decides whether
// to accept the image and when to publish, compact and load it.
protocol::SnapshotResponse Install(Driver& driver, TimeMs now, const protocol::Route& route, Reader input, Store& store,
                                   Writer& applied) {
  if (input.Bytes() != route.group || input.Bytes() != route.from || input.Bytes() != route.to) {
    throw InvalidPacket();
  }

  const auto term = input.Number();
  const auto image = input.data;
  const auto metadata = input.Snapshot();
  const auto state = input.Bytes();
  input.End();

  SnapshotAdmission admission;
  CheckDriver(driver.BeginSnapshotInstall(now, {route, term, metadata}, [] { return std::error_code{}; }, admission));
  if (auto* done = std::get_if<protocol::SnapshotResponse>(&admission)) {
    return *done;
  }

  StagedInstall stage{.verify = [](const auto&) { return std::error_code{}; },
                      .actions = {.publish = [&] { return store.Publish(image); },
                                  .load =
                                      [&] {
                                        applied.Byte(2);
                                        applied.Position(metadata.position);
                                        applied.Bytes(state);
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
    out.data += store.Image();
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
                    Writer& applied, bool snapshots) {
  const auto method = static_cast<braft::RpcMethod>(input.Byte());
  braft::RpcPacket reply;

  if (method == braft::RpcMethod::kInstallSnapshot) {
    if (!snapshots) {
      throw InvalidPacket();
    }

    CheckDriver(wire::EncodeSnapshotReply(Install(driver, now, route, input, store, applied), reply));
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

}  // namespace quorumkit::raft::java
