#ifndef QUORUMKIT_BRAFT_IP_ADDRESS_HPP
#define QUORUMKIT_BRAFT_IP_ADDRESS_HPP

#include <arpa/inet.h>
#include <butil/endpoint.h>
#include <sys/socket.h>

#include <cstring>
#include <string>

namespace quorumkit::braft::detail {

inline std::string IpAddress(const butil::EndPoint& endpoint) {
  sockaddr_storage address{};
  socklen_t size = sizeof(address);
  if (butil::endpoint2sockaddr(endpoint, &address, &size) != 0) {
    return {};
  }

  char text[INET6_ADDRSTRLEN];
  if (address.ss_family == AF_INET) {
    const auto& v4 = reinterpret_cast<const sockaddr_in&>(address).sin_addr;
    return inet_ntop(AF_INET, &v4, text, sizeof(text)) ? std::string(text) : std::string{};
  }

  if (address.ss_family != AF_INET6) {
    return {};
  }

  const auto& v6 = reinterpret_cast<const sockaddr_in6&>(address).sin6_addr;
  if (IN6_IS_ADDR_V4MAPPED(&v6)) {
    in_addr v4;
    std::memcpy(&v4, v6.s6_addr + 12, sizeof(v4));
    return inet_ntop(AF_INET, &v4, text, sizeof(text)) ? std::string(text) : std::string{};
  }

  return inet_ntop(AF_INET6, &v6, text, sizeof(text)) ? std::string(text) : std::string{};
}

}  // namespace quorumkit::braft::detail

#endif
