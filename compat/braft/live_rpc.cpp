#include <butil/time.h>

#include <algorithm>
#include <chrono>
#include <utility>

#include "ip_address.hpp"
#include "live_internal.hpp"
#include "peer_endpoint.hpp"
#include "rpc_call.hpp"
#include "snapshot_client.hpp"

namespace quorumkit::braft {

std::string detail::NormalizeIpEndpoint(const std::string& address) {
  butil::EndPoint endpoint;
  if (address.empty() || detail::EndpointPrefix(address) != address ||
      butil::str2endpoint(address.c_str(), &endpoint) != 0) {
    return {};
  }

  const auto port = std::string_view(address).substr(address.rfind(':') + 1);
  if (port.find_first_not_of('0') == std::string_view::npos) {
    return {};
  }

  // A mapped IPv6 literal would dial IPv4 and bypass a family restriction.
  if (address.front() == '[' && detail::IpAddress(endpoint).find(':') == std::string::npos) {
    return {};
  }

  return butil::endpoint2str(endpoint).c_str();
}

namespace {

struct Connection {
  explicit Connection(std::shared_ptr<const brpc::Authenticator> authenticator)
      : authenticator(std::move(authenticator)) {}

  std::shared_ptr<const brpc::Authenticator> authenticator;
  brpc::Channel channel;
};

std::shared_ptr<brpc::Channel> Connect(const std::string& address, int timeout_ms,
                                       std::shared_ptr<const brpc::Authenticator> authenticator,
                                       const char* load_balancer = nullptr) {
  auto connection = std::make_shared<Connection>(std::move(authenticator));
  brpc::ChannelOptions options;
  options.protocol = "baidu_std";
  options.max_retry = 0;
  options.timeout_ms = timeout_ms;
  options.connect_timeout_ms = std::min(1000, timeout_ms);
  options.auth = connection->authenticator.get();
  if (connection->channel.Init(address.c_str(), load_balancer, &options) != 0) {
    return {};
  }

  // The channel borrows the authenticator. Share ownership of the whole
  // connection so an RPC can outlive its entry in the channel cache.
  return {connection, &connection->channel};
}

bool MatchesFamily(std::string_view endpoint, LiveRuntime::OutboundFamily family) {
  using Family = LiveRuntime::OutboundFamily;
  return !endpoint.empty() && (family == Family::kAny || (endpoint.front() == '[') == (family == Family::kIPv6));
}

bool AllowsOutbound(const std::string& address, LiveRuntime::OutboundFamily family) {
  return family == LiveRuntime::OutboundFamily::kAny || MatchesFamily(detail::NormalizeIpEndpoint(address), family);
}

std::string AddressPool(std::vector<std::string> addresses, LiveRuntime::OutboundFamily family) {
  for (auto& address : addresses) {
    address = detail::NormalizeIpEndpoint(address);
    if (address.empty()) {
      return {};
    }
  }

  std::erase_if(addresses, [family](const auto& address) { return !MatchesFamily(address, family); });
  if (addresses.empty()) {
    return {};
  }

  std::ranges::sort(addresses);
  addresses.erase(std::unique(addresses.begin(), addresses.end()), addresses.end());
  if (addresses.size() == 1) {
    return std::move(addresses.front());
  }

  std::string pool = "list://" + addresses.front();
  for (std::size_t i = 1; i < addresses.size(); ++i) {
    pool += ',';
    pool += addresses[i];
  }

  return pool;
}

}  // namespace

void LiveReplica::Impl::Receive(RpcMethod method, const RpcPacket& packet, RpcReply reply) {
  if (method == RpcMethod::kCaptureSnapshot) {
    SaveSnapshot(detail::LiveNow(), [reply = std::move(reply)](auto ec) { reply(ec, {}); });
    return;
  }

  if (method == RpcMethod::kTransferLeader) {
    reply(TransferLeadership(packet), {});
    return;
  }

  if (method == RpcMethod::kAddPeer || method == RpcMethod::kRemovePeer || method == RpcMethod::kChangePeers) {
    ChangePeers(method, packet, std::move(reply));
    return;
  }

  RpcPacket response;
  if (method != RpcMethod::kInstallSnapshot) {
    const auto ec = driver->Receive(detail::LiveNow(), method, packet, response);
    reply(ec, std::move(response));
    return;
  }

  if (!callbacks.load && !options.driver.snapshot_backend) {
    reply(std::make_error_code(std::errc::not_supported), {});
    return;
  }

  if (download_reply) {
    reply(std::make_error_code(std::errc::operation_in_progress), {});
    return;
  }

  std::shared_ptr<const void> slot;
  if (options.admit_snapshot) {
    slot = options.admit_snapshot(SnapshotDirection::kReceive);
    if (!slot) {
      reply(std::make_error_code(std::errc::device_or_resource_busy), {});
      return;
    }
  }

  std::optional<SnapshotDownloadTask> task;
  const auto ec = driver->BeginSnapshotInstall(detail::LiveNow(), packet, task, response);
  if (ec || !task) {
    reply(ec, std::move(response));
    return;
  }

  download_reply = std::move(reply);
  downloading = true;
  downloads.Post([weak = weak_from_this(), task = std::move(*task), timeout = options.rpc_timeout_ms,
                  retry_window_ms = options.install_timeout_ms, limits = options.download,
                  stop = download_stop.get_token(), authenticator = authenticator, family = outbound_family,
                  slot = std::move(slot)]() mutable {
    Download result{task.id, {static_cast<uint64_t>(task.expected.term), static_cast<uint64_t>(task.expected.index)}};
    if (stop.stop_requested()) {
      result.error = std::make_error_code(std::errc::operation_canceled);
    } else if (!AllowsOutbound(task.reader.address, family)) {
      result.error = std::make_error_code(std::errc::address_family_not_supported);
    } else if (const auto channel = Connect(task.reader.address, timeout, authenticator)) {
      const StagedSnapshot::Fetch fetch = [&](const RpcPacket& request, RpcPacket& response) {
        return detail::CallRpc(*channel, RpcMethod::kGetFile, request, response, stop);
      };
      const StagedSnapshot::WaitForRetry retry = [&](auto elapsed) {
        const auto& rate = limits.rate_limit;
        const auto delay = rate && rate->retry_delay ? rate->retry_delay() : std::chrono::milliseconds(100);
        return detail::WaitForSnapshotRetry(elapsed, std::chrono::milliseconds(retry_window_ms), delay, stop);
      };

      result.stage = StagedSnapshot::Download(task.storage, task.expected, task.reader.reader_id, limits, fetch,
                                              result.error, retry);
    } else {
      result.error = std::make_error_code(std::errc::host_unreachable);
    }

    slot.reset();
    if (auto self = weak.lock()) {
      self->worker.Post([weak, result = std::move(result)]() mutable {
        if (auto state = weak.lock()) {
          state->FinishDownload(std::move(result));
        }
      });
    }
  });
}

void LiveReplica::Impl::FinishDownload(Download result) {
  downloading = false;
  if (stop_pending) {
    result.stage.reset();
    MaybeFinishStop();
    return;
  }

  // Always settle the driver's ticket, even if the download failed.
  // The driver knows the current term and whether a later commit now
  // covers this cut. Keep the file error local to the receiving voter.
  RpcPacket response;
  auto reply = std::exchange(download_reply, {});
  const auto ec =
      driver->CompleteSnapshotInstall(detail::LiveNow(), result.id, result.stage.get(), callbacks.load, response);
  if (result.error && callbacks.download_failed) {
    callbacks.download_failed(result.cut, result.error);
  }

  reply(ec, std::move(response));
  AfterEvent();
}

void LiveReplica::Impl::QueueReply(RequestToken token, std::error_code ec, RpcPacket reply, TimeMs sent) {
  token.snapshot_reader.reset();
  (void)Enqueue(
      [token = std::move(token), ec, reply = std::move(reply), sent](Impl& state) mutable {
        (void)state.driver->Complete(detail::LiveNow(), token, ec ? std::nullopt : std::optional{std::move(reply)},
                                     sent);
      },
      true);
}

void LiveReplica::Impl::SendSnapshot(std::shared_ptr<brpc::Channel> channel, OutboundRequest request,
                                     std::shared_ptr<const void> slot) {
  const auto number = request.token.replication_id;
  const auto id =
      detail::StartRpc(*channel, RpcMethod::kInstallSnapshot, request.packet,
                       [weak = weak_from_this(), channel, token = std::move(request.token), slot = std::move(slot)](
                           auto ec, auto reply) mutable {
                         slot.reset();
                         token.snapshot_reader.reset();
                         if (auto self = weak.lock()) {
                           self->worker.Post([weak, token = std::move(token), ec, reply = std::move(reply)]() mutable {
                             if (auto state = weak.lock()) {
                               state->snapshot_sends.erase(token.replication_id);
                               if (state->stop_pending) {
                                 state->MaybeFinishStop();
                               } else {
                                 state->QueueReply(std::move(token), ec, std::move(reply));
                               }
                             }
                           });
                         }
                       });
  if (id) {
    snapshot_sends.emplace(number, *id);
  }
}

void LiveReplica::Impl::Send(OutboundRequest request) {
  const auto address = resolve_peer
                           ? AddressPool(resolve_peer(options.replica.group_id, request.token.peer), outbound_family)
                           : std::string(detail::PeerEndpoint(request.token.peer));
  const auto method = request.token.method;
  const auto timeout = method == RpcMethod::kInstallSnapshot ? options.install_timeout_ms : options.rpc_timeout_ms;
  const auto key = std::make_pair(address, timeout);
  auto existing = channels.find(key);
  if (existing == channels.end() && !address.empty() && (resolve_peer || AllowsOutbound(address, outbound_family))) {
    const char* balancer = address.starts_with("list://") ? "rr" : nullptr;
    if (auto channel = Connect(address, timeout, authenticator, balancer)) {
      if (channels.size() >= 256) {
        channels.clear();
      }

      existing = channels.emplace(key, std::move(channel)).first;
    }
  }

  if (existing == channels.end()) {
    QueueReply(std::move(request.token), std::make_error_code(std::errc::host_unreachable), {});
    return;
  }

  const auto channel = existing->second;
  if (method == RpcMethod::kInstallSnapshot) {
    std::shared_ptr<const void> slot;
    if (options.admit_snapshot) {
      slot = options.admit_snapshot(SnapshotDirection::kSend);
      if (!slot) {
        QueueReply(std::move(request.token), std::make_error_code(std::errc::device_or_resource_busy), {});
        return;
      }
    }

    SendSnapshot(channel, std::move(request), std::move(slot));
    return;
  }

  const auto sent = method == RpcMethod::kAppendEntries ? static_cast<TimeMs>(butil::monotonic_time_ms()) : 0;
  SendRpc(*channel, method, std::move(request.packet),
          [weak = weak_from_this(), channel, token = std::move(request.token), sent](auto ec, auto reply) mutable {
            if (auto self = weak.lock()) {
              self->QueueReply(std::move(token), ec, std::move(reply), sent);
            }
          });
}

}  // namespace quorumkit::braft
