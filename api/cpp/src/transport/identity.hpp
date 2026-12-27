#pragma once

#include <openssl/ssl.h>

#include <boost/asio/ip/tcp.hpp>
#include <boost/asio/ssl/context.hpp>
#include <filesystem>
#include <map>
#include <memory>
#include <string>

namespace quorumkit::transport {

struct Route {
  boost::asio::ip::tcp::endpoint address;
  std::unique_ptr<X509, decltype(&X509_free)> certificate;
};

// The host enrolls each name and certificate together. Both sides use
// the same table. No name from an incoming packet selects a route.
class Identity {
 public:
  Identity(const std::filesystem::path& directory, const std::string& local);

  boost::asio::ssl::context& context() { return context_; }
  const Route& at(const std::string& name) const { return routes_.at(name); }
  bool Contains(const std::string& name) const { return routes_.contains(name); }

  // Return the name pinned to the peer's certificate. Empty means refusal.
  std::string Authenticate(SSL* connection) const;

 private:
  boost::asio::ssl::context context_{boost::asio::ssl::context::tls};
  std::map<std::string, Route> routes_;
};

}  // namespace quorumkit::transport
