#include "quorumkit/braft/rpc.hpp"

#include <brpc/authenticator.h>
#include <brpc/channel.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <google/protobuf/descriptor.pb.h>
#include <google/protobuf/dynamic_message.h>

#include <array>
#include <atomic>
#include <cerrno>
#include <future>
#include <new>
#include <optional>
#include <utility>

#include "append_entries.pb.h"
#include "append_limits.hpp"
#include "cli.pb.h"
#include "ip_address.hpp"
#include "request_vote.pb.h"
#include "rpc_call.hpp"
#include "rpc_route.hpp"
#include "snapshot_transfer.pb.h"
#include "storage_meta.pb.h"

namespace quorumkit::braft {
namespace {

namespace wire = compat::wire;
namespace pb = google::protobuf;

constexpr std::size_t kMethodCount = static_cast<std::size_t>(RpcMethod::kResetPeer) + 1;

struct MethodSpec {
  const char* name;
  const pb::Descriptor* request;
  const pb::Descriptor* response;
};

class Schema {
 public:
  Schema() : factory_(&pool_) {
    const std::array files{wire::RequestVoteRequest::descriptor()->file(),
                           wire::AppendEntriesRequest::descriptor()->file(), wire::SnapshotMeta::descriptor()->file(),
                           wire::InstallSnapshotRequest::descriptor()->file(),
                           wire::GetLeaderRequest::descriptor()->file()};
    pb::FileDescriptorProto services;
    services.set_name("quorumkit/braft/transport_services.proto");
    services.set_package("braft");
    services.set_syntax("proto2");
    for (const auto* file : files) {
      pb::FileDescriptorProto imported;
      file->CopyTo(&imported);
      if (pool_.BuildFile(imported) == nullptr) {
        return;
      }

      services.add_dependency(file->name());
    }

    // The messages are private to QuorumKit. The brpc method names match
    // braft's names. Use a separate pool so braft can be linked too.
    const std::array<MethodSpec, kMethodCount> methods{{
        {"pre_vote", wire::RequestVoteRequest::descriptor(), wire::RequestVoteResponse::descriptor()},
        {"request_vote", wire::RequestVoteRequest::descriptor(), wire::RequestVoteResponse::descriptor()},
        {"append_entries", wire::AppendEntriesRequest::descriptor(), wire::AppendEntriesResponse::descriptor()},
        {"install_snapshot", wire::InstallSnapshotRequest::descriptor(), wire::InstallSnapshotResponse::descriptor()},
        {"timeout_now", wire::TimeoutNowRequest::descriptor(), wire::TimeoutNowResponse::descriptor()},
        {"get_file", wire::GetFileRequest::descriptor(), wire::GetFileResponse::descriptor()},
        {"get_leader", wire::GetLeaderRequest::descriptor(), wire::GetLeaderResponse::descriptor()},
        {"snapshot", wire::SnapshotRequest::descriptor(), wire::SnapshotResponse::descriptor()},
        {"transfer_leader", wire::TransferLeaderRequest::descriptor(), wire::TransferLeaderResponse::descriptor()},
        {"add_peer", wire::PeerChangeRequest::descriptor(), wire::ChangePeersResponse::descriptor()},
        {"remove_peer", wire::PeerChangeRequest::descriptor(), wire::ChangePeersResponse::descriptor()},
        {"change_peers", wire::ChangePeersRequest::descriptor(), wire::ChangePeersResponse::descriptor()},
        {"reset_peer", wire::ResetPeerRequest::descriptor(), wire::ResetPeerResponse::descriptor()},
    }};
    const std::array names{"RaftService", "FileService", "CliService"};
    const std::array starts{std::size_t{0}, static_cast<std::size_t>(RpcMethod::kGetFile),
                            static_cast<std::size_t>(RpcMethod::kGetLeader), methods.size()};
    for (std::size_t service = 0; service < names.size(); ++service) {
      auto* descriptor = services.add_service();
      descriptor->set_name(names[service]);
      for (auto i = starts[service]; i < starts[service + 1]; ++i) {
        auto* method = descriptor->add_method();
        method->set_name(methods[i].name);
        method->set_input_type("." + std::string(methods[i].request->full_name()));
        method->set_output_type("." + std::string(methods[i].response->full_name()));
      }
    }

    if (const auto* built = pool_.BuildFile(services)) {
      for (std::size_t service = 0; service < names.size(); ++service) {
        for (auto i = starts[service]; i < starts[service + 1]; ++i) {
          methods_[i] = built->service(static_cast<int>(service))->method(static_cast<int>(i - starts[service]));
        }
      }
    }
  }

  const pb::MethodDescriptor* Method(RpcMethod method) const {
    const auto index = static_cast<std::size_t>(method);
    return index < methods_.size() ? methods_[index] : nullptr;
  }

  const pb::Message& Prototype(const pb::Descriptor* type) { return *factory_.GetPrototype(type); }

 private:
  pb::DescriptorPool pool_;
  pb::DynamicMessageFactory factory_;
  std::array<const pb::MethodDescriptor*, kMethodCount> methods_{};
};

Schema& RpcSchema() {
  static Schema schema;
  return schema;
}

class IncomingCall final {
 public:
  IncomingCall(brpc::Controller& controller, pb::Message& response, pb::Closure* done)
      : controller_(controller), response_(response), done_(done) {}

  ~IncomingCall() { Complete(std::make_error_code(std::errc::operation_canceled), {}); }

  void Complete(std::error_code ec, const RpcPacket& packet) {
    if (finished_.exchange(true)) {
      return;
    }

    brpc::ClosureGuard done(done_);
    if (ec) {
      controller_.SetFailed(ec.value(), "QuorumKit RPC failed: %s", ec.message().c_str());
      return;
    }

    if (!response_.ParseFromString(packet.body)) {
      controller_.SetFailed(EINVAL, "QuorumKit returned a malformed reply");
      return;
    }

    if (!packet.attachment.empty() && controller_.response_attachment().append(packet.attachment) != 0) {
      controller_.SetFailed(ENOMEM, "Could not attach the QuorumKit reply");
    }
  }

 private:
  brpc::Controller& controller_;
  pb::Message& response_;
  pb::Closure* done_;
  std::atomic<bool> finished_{false};
};

class Service final : public pb::Service {
 public:
  Service(const pb::ServiceDescriptor& descriptor, std::size_t method_base, AddressedRpcDispatch dispatch,
          detail::ResolveRoute resolve)
      : descriptor_(descriptor),
        method_base_(method_base),
        dispatch_(std::move(dispatch)),
        resolve_(std::move(resolve)) {}

  const pb::ServiceDescriptor* GetDescriptor() override { return &descriptor_; }

  const pb::Message& GetRequestPrototype(const pb::MethodDescriptor* method) const override {
    return RpcSchema().Prototype(method->input_type());
  }

  const pb::Message& GetResponsePrototype(const pb::MethodDescriptor* method) const override {
    return RpcSchema().Prototype(method->output_type());
  }

  void CallMethod(const pb::MethodDescriptor* method, pb::RpcController* controller, const pb::Message* request,
                  pb::Message* response, pb::Closure* done) override {
    auto& brpc_controller = static_cast<brpc::Controller&>(*controller);
    brpc::ClosureGuard guard(done);
    if (method->service() != &descriptor_) {
      controller->SetFailed("RPC method does not belong to this service");
      return;
    }

    std::shared_ptr<IncomingCall> call;
    try {
      call = std::make_shared<IncomingCall>(brpc_controller, *response, done);
    } catch (const std::bad_alloc&) {
      brpc_controller.SetFailed(ENOMEM, "Could not allocate the RPC call");
      return;
    }

    guard.release();
    const auto id = static_cast<RpcMethod>(method_base_ + static_cast<std::size_t>(method->index()));
    try {
      RpcAddress address{
          .remote_ip = detail::IpAddress(brpc_controller.remote_side()), .group = {}, .sender = {}, .recipient = {}};
      if (const auto* auth = brpc_controller.auth_context()) {
        address.authenticated_user = auth->user();
      }

      const auto* type = request->GetDescriptor();
      const auto* fields = request->GetReflection();
      if (id == RpcMethod::kGetFile) {
        address.reader_id = fields->GetInt64(*request, type->FindFieldByName("reader_id"));
      } else {
        address.group = fields->GetString(*request, type->FindFieldByName("group_id"));
        const auto* recipient = type->FindFieldByName("leader_id");
        if (recipient == nullptr) {
          recipient = type->FindFieldByName("peer_id");
        }

        address.recipient = fields->GetString(*request, recipient);
        if (const auto* sender = type->FindFieldByName("server_id")) {
          address.sender = fields->GetString(*request, sender);
        } else if (fields->HasField(*request, recipient) && address.recipient.empty()) {
          call->Complete(std::make_error_code(std::errc::invalid_argument), {});
          return;
        }
      }

      std::shared_ptr<const detail::ReplicaRoute> route;
      if (resolve_) {
        if (auto ec = resolve_(id, address, route)) {
          call->Complete(ec, {});
          return;
        }
      }

      const auto& attachment = brpc_controller.request_attachment();
      if (id == RpcMethod::kAppendEntries) {
        const auto limits = route ? route->append_limits : AppendEntriesLimits{};
        if (!detail::FitsAppendLimits(*request, attachment.size(), limits)) {
          call->Complete(std::make_error_code(std::errc::message_size), {});
          return;
        }
      }

      RpcPacket packet;
      if (!request->SerializeToString(&packet.body)) {
        call->Complete(std::make_error_code(std::errc::invalid_argument), {});
        return;
      }

      packet.attachment = attachment.to_string();
      auto reply = [call](std::error_code ec, RpcPacket response) { call->Complete(ec, response); };
      if (route) {
        route->dispatch(id, std::move(packet), std::move(reply));
      } else {
        dispatch_(id, address, std::move(packet), std::move(reply));
      }
    } catch (const std::bad_alloc&) {
      call->Complete(std::make_error_code(std::errc::not_enough_memory), {});
    } catch (...) {
      call->Complete(std::make_error_code(std::errc::io_error), {});
    }
  }

 private:
  const pb::ServiceDescriptor& descriptor_;
  std::size_t method_base_;
  AddressedRpcDispatch dispatch_;
  detail::ResolveRoute resolve_;
};

class OutgoingCall final : public pb::Closure {
 public:
  explicit OutgoingCall(const pb::MethodDescriptor& method, RpcReply reply)
      : request(RpcSchema().Prototype(method.input_type()).New()),
        response(RpcSchema().Prototype(method.output_type()).New()),
        reply_(std::move(reply)) {}

  void Run() override {
    const std::unique_ptr<OutgoingCall> self(this);
    if (controller.Failed()) {
      reply_({controller.ErrorCode(), std::system_category()}, {});
      return;
    }

    RpcPacket packet;
    if (!response->SerializeToString(&packet.body)) {
      reply_(std::make_error_code(std::errc::bad_message), {});
      return;
    }

    packet.attachment = controller.response_attachment().to_string();
    reply_({}, std::move(packet));
  }

  brpc::Controller controller;
  std::unique_ptr<pb::Message> request;
  std::unique_ptr<pb::Message> response;

 private:
  RpcReply reply_;
};

std::unique_ptr<pb::Service> MakeService(RpcMethod first_method, AddressedRpcDispatch dispatch,
                                         detail::ResolveRoute resolve = {}) {
  const auto* method = RpcSchema().Method(first_method);
  if (method == nullptr || (!dispatch && !resolve)) {
    return nullptr;
  }

  return std::make_unique<Service>(*method->service(), static_cast<std::size_t>(first_method), std::move(dispatch),
                                   std::move(resolve));
}

AddressedRpcDispatch IgnoreAddress(RpcDispatch dispatch) {
  if (!dispatch) {
    return {};
  }

  return [dispatch = std::move(dispatch)](RpcMethod method, const RpcAddress&, RpcPacket packet, RpcReply reply) {
    dispatch(method, std::move(packet), std::move(reply));
  };
}

}  // namespace

std::unique_ptr<pb::Service> MakeRaftRpcService(RpcDispatch dispatch) {
  return MakeAddressedRaftRpcService(IgnoreAddress(std::move(dispatch)));
}

std::unique_ptr<pb::Service> MakeFileRpcService(RpcDispatch dispatch) {
  return MakeAddressedFileRpcService(IgnoreAddress(std::move(dispatch)));
}

std::unique_ptr<pb::Service> MakeAddressedRaftRpcService(AddressedRpcDispatch dispatch) {
  return MakeService(RpcMethod::kPreVote, std::move(dispatch));
}

std::unique_ptr<pb::Service> detail::MakeRoutedRaftRpcService(ResolveRoute resolve) {
  return MakeService(RpcMethod::kPreVote, {}, std::move(resolve));
}

std::unique_ptr<pb::Service> MakeAddressedFileRpcService(AddressedRpcDispatch dispatch) {
  return MakeService(RpcMethod::kGetFile, std::move(dispatch));
}

std::unique_ptr<pb::Service> MakeAddressedCliRpcService(AddressedRpcDispatch dispatch) {
  return MakeService(RpcMethod::kGetLeader, std::move(dispatch));
}

std::optional<brpc::CallId> detail::StartRpc(brpc::Channel& channel, RpcMethod method, const RpcPacket& packet,
                                             RpcReply reply, int timeout_ms) {
  const auto* descriptor = RpcSchema().Method(method);
  if (descriptor == nullptr) {
    reply(std::make_error_code(std::errc::invalid_argument), {});
    return std::nullopt;
  }

  auto call = std::make_unique<OutgoingCall>(*descriptor, std::move(reply));
  if (timeout_ms > 0) {
    call->controller.set_timeout_ms(timeout_ms);
  }

  if (method == RpcMethod::kResetPeer) {
    call->controller.set_max_retry(0);
    call->controller.set_backup_request_ms(-1);
  }

  if (!call->request->ParseFromString(packet.body)) {
    call->controller.SetFailed(EINVAL, "Invalid QuorumKit RPC request");
    call.release()->Run();
    return std::nullopt;
  }

  if (!packet.attachment.empty() && call->controller.request_attachment().append(packet.attachment) != 0) {
    call->controller.SetFailed(ENOMEM, "Could not attach the QuorumKit request");
    call.release()->Run();
    return std::nullopt;
  }

  auto* pending = call.release();
  const auto id = pending->controller.call_id();
  channel.CallMethod(descriptor, &pending->controller, pending->request.get(), pending->response.get(), pending);
  return id;
}

void SendRpc(brpc::Channel& channel, RpcMethod method, RpcPacket packet, RpcReply reply) {
  (void)detail::StartRpc(channel, method, packet, std::move(reply));
}

std::error_code detail::CallRpc(brpc::Channel& channel, RpcMethod method, const RpcPacket& request, RpcPacket& response,
                                std::stop_token stop, int timeout_ms) {
  const auto canceled = std::make_error_code(std::errc::operation_canceled);
  if (stop.stop_requested()) {
    return canceled;
  }

  auto done = std::make_shared<std::promise<std::error_code>>();
  auto completed = done->get_future();
  const auto id = StartRpc(
      channel, method, request,
      [&response, done](auto error, auto packet) {
        response = std::move(packet);
        done->set_value(error);
      },
      timeout_ms);
  const std::stop_callback cancel(stop, [id] {
    if (id) {
      brpc::StartCancel(*id);
    }
  });
  const auto ec = completed.get();

  // The callback wakes the caller before destroying the call's messages.
  if (id) {
    brpc::Join(*id);
  }

  return stop.stop_requested() ? canceled : ec;
}

}  // namespace quorumkit::braft
