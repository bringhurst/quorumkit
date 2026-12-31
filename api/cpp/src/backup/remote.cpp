// The uploader and the recovery worker use different TLS identities.
// Only the uploader can add objects to the server's private directory.
#include "remote.hpp"

#include <algorithm>
#include <stdexcept>

#include "quorumkit/transport.h"
#include "record_io.hpp"

namespace quorumkit::backup {
namespace {

using Link = std::unique_ptr<quorumkit_transport, decltype(&quorumkit_transport_close)>;
constexpr std::string_view kVersion = "QKAR\x01";
enum class Method : uint8_t { kCreate = 1, kRead };
enum class Code : uint8_t { kCreated = 1, kExists, kUnknown, kData, kMissing, kDenied, kInvalid, kFailed, kDamaged };

void Fail(std::errc error) { throw std::system_error(std::make_error_code(error)); }

void Name(const std::string& value) {
  if (value.empty() || value.size() > 256 || value.find('\0') != std::string::npos) {
    throw std::invalid_argument("Invalid archive peer name");
  }
}

Link Connect(const Route& route) {
  ValidateKey({route.instance, "probe", {}}, 0);
  Name(route.local);
  if (route.credentials.empty() || route.credentials.string().find('\0') != std::string::npos) {
    throw std::invalid_argument("Invalid archive transport directory");
  }

  // The group is also checked inside TLS on every new connection.
  quorumkit_transport* handle = nullptr;
  const auto group = "archive." + route.instance;
  if (quorumkit_transport_open(group.c_str(), route.local.c_str(), route.credentials.c_str(), route.timeout_ms,
                               &handle) != QUORUMKIT_TRANSPORT_OK) {
    throw std::runtime_error("Cannot open the archive transport");
  }
  return {handle, quorumkit_transport_close};
}

const uint8_t* Data(const std::string& packet) { return reinterpret_cast<const uint8_t*>(packet.data()); }

std::string_view Body(const quorumkit_transport_event& event) {
  if (event.size < kVersion.size() + 1) throw bytes::InvalidPacket();
  const std::string_view packet(reinterpret_cast<const char*>(event.data), event.size);
  if (!packet.starts_with(kVersion)) throw bytes::InvalidPacket();
  return packet.substr(kVersion.size());
}

std::string Response(Code code) {
  std::string packet(kVersion);
  packet.push_back(static_cast<char>(code));
  return packet;
}

std::string Handle(Destination& store, const Route& route, bool upload, const quorumkit_transport_event& event,
                   Deadline deadline) {
  bytes::Reader input{Body(event)};
  const auto method = static_cast<Method>(input.Byte());
  if (method == Method::kCreate && !upload) return Response(Code::kDenied);

  Key key{input.Bytes(128), input.Bytes(128), {}};
  if (key.instance != route.instance) return Response(Code::kDenied);

  // Zero identifies the manifest. The first part has wire number one.
  const auto number = input.Number();
  if (number > uint64_t{UINT32_MAX} + 1) throw bytes::InvalidPacket();
  if (number) key.part = static_cast<uint32_t>(number - 1);
  const auto length = input.Number();
  ValidateKey(key, length);

  if (method == Method::kRead) {
    input.End();
    auto reply = Response(Code::kData);
    const auto header = reply.size();
    reply.reserve(header + length);

    store.Open(
        key, length,
        [&](auto block) {
          if (block.size() > length - (reply.size() - header)) throw bytes::InvalidPacket();
          reply.append(block.data(), block.size());
        },
        deadline);
    if (reply.size() - header != length) throw bytes::InvalidPacket();
    return reply;
  }

  if (method != Method::kCreate || input.data.size() != length) throw bytes::InvalidPacket();

  // The event owns the request until the next transport call. The
  // destination must finish reading it before this handler returns.
  const auto read = [&](uint64_t offset, std::span<char> block) {
    if (offset > length || block.size() > length - offset) throw bytes::InvalidPacket();
    std::ranges::copy(input.data.substr(offset, block.size()), block.begin());
  };
  switch (store.Create(key, length, read, deadline)) {
    case Creation::kCreated:
      return Response(Code::kCreated);
    case Creation::kExists:
      return Response(Code::kExists);
    case Creation::kUnknown:
      return Response(Code::kUnknown);
  }
  throw bytes::InvalidPacket();
}

std::string Answer(Destination& store, const Route& route, bool upload, const quorumkit_transport_event& event) {
  try {
    return Handle(store, route, upload, event, {Deadline::Clock::now() + std::chrono::milliseconds(route.timeout_ms)});
  } catch (const std::system_error& error) {
    if (error.code() == std::errc::no_such_file_or_directory) return Response(Code::kMissing);
    if (error.code() == std::errc::permission_denied) return Response(Code::kDenied);
    return Response(Code::kFailed);
  } catch (const bytes::InvalidPacket&) {
    return Response(Code::kInvalid);
  } catch (const std::logic_error&) {
    return Response(Code::kInvalid);
  } catch (const std::runtime_error&) {
    return Response(Code::kDamaged);
  }
}

class Client final : public Destination {
 public:
  Client(const Route& route, std::string server)
      : instance_(route.instance), server_(std::move(server)), link_(Connect(route)) {
    Name(server_);
    if (route.local == server_) throw std::invalid_argument("Select a different archive server");
  }

  Creation Create(const Key& key, uint64_t length, const SourceRead& read, Deadline deadline) override {
    deadline.Check();
    auto packet = Request(Method::kCreate, key, length);
    const auto header = packet.size();
    packet.resize(header + length);

    for (uint64_t offset = 0; offset < length;) {
      deadline.Check();
      const auto size = std::min<uint64_t>(65536, length - offset);
      read(offset, {packet.data() + header + offset, size});
      offset += size;
    }

    const auto reply = Call(packet, deadline);
    if (reply.size() != 1) throw bytes::InvalidPacket();
    switch (static_cast<Code>(reply.front())) {
      case Code::kCreated:
        return Creation::kCreated;
      case Code::kExists:
        return Creation::kExists;
      case Code::kUnknown:
        return Creation::kUnknown;
      default:
        throw bytes::InvalidPacket();
    }
  }

  void Open(const Key& key, uint64_t length, const Sink& write, Deadline deadline) override {
    const auto reply = Call(Request(Method::kRead, key, length), deadline);
    if (static_cast<Code>(reply.front()) == Code::kUnknown) Fail(std::errc::timed_out);
    if (static_cast<Code>(reply.front()) != Code::kData || reply.size() - 1 != length) throw bytes::InvalidPacket();

    auto data = std::string_view(reply).substr(1);
    while (!data.empty()) {
      deadline.Check();
      const auto block = data.substr(0, 65536);
      write({block.data(), block.size()});
      data.remove_prefix(block.size());
    }
    deadline.Check();
  }

 private:
  std::string Request(Method method, const Key& key, uint64_t length) const {
    ValidateKey(key, length);
    if (key.instance != instance_) throw std::invalid_argument("Wrong source instance");

    bytes::Writer out;
    out.data = kVersion;
    out.Byte(static_cast<uint8_t>(method));
    out.Bytes(key.instance);
    out.Bytes(key.job);
    out.Long(key.part ? uint64_t{*key.part} + 1 : 0);
    out.Long(length);
    return std::move(out.data);
  }

  std::string Call(const std::string& packet, Deadline deadline) {
    deadline.Check();
    uint64_t call;
    const auto sent = quorumkit_transport_send(link_.get(), server_.c_str(), Data(packet), packet.size(), &call);
    if (sent == QUORUMKIT_TRANSPORT_BUSY) Fail(std::errc::resource_unavailable_try_again);
    if (sent != QUORUMKIT_TRANSPORT_OK) Fail(std::errc::io_error);

    // Canceling an outgoing call cannot revoke a completed remote create.
    // Reconcile the same key before making another publication decision.
    for (;;) {
      const auto now = Deadline::Clock::now();
      if (now >= deadline.end || deadline.stop.stop_requested()) {
        (void)quorumkit_transport_cancel(link_.get(), call);
        deadline.Check();
      }

      const auto left = std::chrono::ceil<std::chrono::milliseconds>(deadline.end - now).count();
      const auto wait = static_cast<uint32_t>(std::min<int64_t>(left, 50));
      quorumkit_transport_event event;
      const auto status = quorumkit_transport_next(link_.get(), wait, &event);
      if (status == QUORUMKIT_TRANSPORT_IDLE) continue;
      if (status != QUORUMKIT_TRANSPORT_OK) Fail(std::errc::io_error);
      if (event.kind == QUORUMKIT_TRANSPORT_REQUEST) {
        (void)quorumkit_transport_cancel(link_.get(), event.number);
        continue;
      }

      if (event.number != call || event.peer != server_) throw bytes::InvalidPacket();
      deadline.Check();
      if (event.kind == QUORUMKIT_TRANSPORT_AUTH) Fail(std::errc::permission_denied);
      if (event.kind != QUORUMKIT_TRANSPORT_REPLY) return std::string(1, static_cast<char>(Code::kUnknown));

      const auto body = Body(event);
      const auto code = static_cast<Code>(body.front());
      if (code != Code::kData && body.size() != 1) throw bytes::InvalidPacket();
      if (code == Code::kDenied) Fail(std::errc::permission_denied);
      if (code == Code::kMissing) Fail(std::errc::no_such_file_or_directory);
      if (code == Code::kFailed) Fail(std::errc::io_error);
      if (code == Code::kInvalid) throw bytes::InvalidPacket();
      if (code == Code::kDamaged) throw std::runtime_error("Damaged archive object");
      return std::string(body);
    }
  }

  std::string instance_, server_;
  Link link_;
};

}  // namespace

std::unique_ptr<Destination> Remote(const Route& route, std::string server) {
  return std::make_unique<Client>(route, std::move(server));
}

void Serve(const Route& route, const std::string& writer, const std::string& reader, Destination& store,
           std::stop_token stop, const std::function<void()>& ready) {
  Name(writer);
  Name(reader);
  if (writer == reader || route.local == writer || route.local == reader) {
    throw std::invalid_argument("Use separate upload, recovery and server identities");
  }

  const auto link = Connect(route);
  ready();

  while (!stop.stop_requested()) {
    quorumkit_transport_event event;
    const auto status = quorumkit_transport_next(link.get(), 50, &event);
    if (status == QUORUMKIT_TRANSPORT_IDLE) continue;
    if (status != QUORUMKIT_TRANSPORT_OK || event.kind != QUORUMKIT_TRANSPORT_REQUEST) Fail(std::errc::io_error);

    const bool upload = event.peer == writer;
    const auto reply = upload || event.peer == reader ? Answer(store, route, upload, event) : Response(Code::kDenied);
    const auto sent = quorumkit_transport_reply(link.get(), event.number, Data(reply), reply.size());
    // A lost reply leaves an immutable object available for read-back.
    if (sent == QUORUMKIT_TRANSPORT_BUSY) {
      (void)quorumkit_transport_cancel(link.get(), event.number);
    } else if (sent != QUORUMKIT_TRANSPORT_OK && sent != QUORUMKIT_TRANSPORT_EXPIRED) {
      Fail(std::errc::io_error);
    }
  }
}

}  // namespace quorumkit::backup
