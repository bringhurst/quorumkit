// Can a recovery site read a protected object after the writer goes away?
// Use an archive-only TLS roster. The server gets no recovery key.
#pragma once

#include "destination.hpp"

namespace quorumkit::backup {

struct Route {
  std::string instance;
  std::string local;
  std::filesystem::path credentials;
  uint32_t timeout_ms;
};

// Use and close the destination on its opening thread. Each call sends
// one immutable object or requests an exact key and expected byte count.
std::unique_ptr<Destination> Remote(const Route& route, std::string server);

// Serve one instance on this thread until stop. The uploader can create
// objects and read them back. The recovery peer can only read. There is
// no remote deletion or voter operation on this connection.
void Serve(const Route& route, const std::string& writer, const std::string& reader, Destination& store,
           std::stop_token stop, const std::function<void()>& ready);

}  // namespace quorumkit::backup
