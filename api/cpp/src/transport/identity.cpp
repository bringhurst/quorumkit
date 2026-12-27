#include "identity.hpp"

#include <openssl/pem.h>

#include <array>
#include <charconv>
#include <ctime>
#include <fstream>
#include <stdexcept>
#include <string_view>
#include <utility>

// Can the cashier at C answer for B? Require the key enrolled for B
// on every connection. Each peer certificate is its own trust anchor.
// See TLS 1.3 (RFC 8446 §§4.2 and 4.4) and the groups in RFC 10024.
namespace quorumkit::transport {
namespace {

void Require(bool ok) {
  if (!ok) {
    throw std::invalid_argument("Check the TLS provider, roster and keys");
  }
}

std::string Field(std::string_view& line) {
  const auto end = line.find(' ');
  Require(end != 0 && end != line.npos);

  std::string value(line.substr(0, end));
  line.remove_prefix(end + 1);
  return value;
}

Route Read(const std::filesystem::path& directory, std::string_view& line) {
  const auto ip = boost::asio::ip::make_address(Field(line));
  const auto service = Field(line);
  uint16_t port = 0;
  const auto end = service.data() + service.size();
  const auto parsed = std::from_chars(service.data(), end, port);
  Require(parsed.ec == std::errc{} && parsed.ptr == end && port != 0);

  const std::filesystem::path file(Field(line));
  Require(!file.has_parent_path() && file.extension() == ".pem");
  std::unique_ptr<BIO, decltype(&BIO_free)> input(BIO_new_file((directory / file).c_str(), "r"), BIO_free);
  Require(input != nullptr);

  std::unique_ptr<X509, decltype(&X509_free)> cert(PEM_read_bio_X509(input.get(), nullptr, nullptr, nullptr),
                                                   X509_free);
  Require(cert != nullptr);
  auto* key = X509_get0_pubkey(cert.get());
  Require(key && EVP_PKEY_is_a(key, "ML-DSA-65") && X509_self_signed(cert.get(), 1) == 1);

  const auto now = std::time(nullptr);
  const auto start = ASN1_TIME_cmp_time_t(X509_get0_notBefore(cert.get()), now);
  Require((start == -1 || start == 0) && ASN1_TIME_cmp_time_t(X509_get0_notAfter(cert.get()), now) == 1);

  return {{ip, port}, std::move(cert)};
}

void Configure(SSL_CTX* context) {
  Require(SSL_CTX_set_min_proto_version(context, TLS1_3_VERSION) == 1);
  Require(SSL_CTX_set_max_proto_version(context, TLS1_3_VERSION) == 1);
  Require(SSL_CTX_set1_groups_list(context, "X25519MLKEM768:SecP384r1MLKEM1024") == 1);
  Require(SSL_CTX_set1_sigalgs_list(context, "mldsa65") == 1);

  SSL_CTX_set_verify(context, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
  SSL_CTX_set_verify_depth(context, 0);
  SSL_CTX_set_session_cache_mode(context, SSL_SESS_CACHE_OFF);
  Require(SSL_CTX_set_num_tickets(context, 0) == 1);
  Require(SSL_CTX_set_max_early_data(context, 0) == 1);

  // Refuse encrypted PEM files without prompting on the host's stdin.
  SSL_CTX_set_default_passwd_cb(context, [](char*, int, int, void*) { return 0; });
}

}  // namespace

Identity::Identity(const std::filesystem::path& directory, const std::string& local) {
  auto* context = context_.native_handle();
  Configure(context);

  std::ifstream roster(directory / "peers");
  std::array<char, 1024> row;
  while (roster.getline(row.data(), row.size())) {
    Require(!roster.eof() && routes_.size() < 512);
    std::string_view name(row.data(), roster.gcount() - 1);
    Require(name.find_first_of("\0\r", 0, 2) == name.npos);

    auto route = Read(directory, name);
    Require(!name.empty() && name.size() <= 256);
    auto* cert = route.certificate.get();
    for (const auto& [peer, other] : routes_) {
      Require(route.address != other.address);
      Require(EVP_PKEY_eq(X509_get0_pubkey(cert), X509_get0_pubkey(other.certificate.get())) == 0);
    }

    Require(X509_STORE_add_cert(SSL_CTX_get_cert_store(context), cert) == 1);
    Require(routes_.emplace(name, std::move(route)).second);
  }

  Require(roster.eof() && !roster.bad() && Contains(local));
  Require(SSL_CTX_use_certificate(context, at(local).certificate.get()) == 1);
  Require(SSL_CTX_use_PrivateKey_file(context, (directory / "identity.key").c_str(), SSL_FILETYPE_PEM) == 1);
  Require(SSL_CTX_check_private_key(context) == 1);
}

std::string Identity::Authenticate(SSL* connection) const {
  const auto* negotiated = SSL_get0_group_name(connection);
  if (!negotiated || SSL_version(connection) != TLS1_3_VERSION || SSL_session_reused(connection) ||
      SSL_get_early_data_status(connection) != SSL_EARLY_DATA_NOT_SENT) {
    return {};
  }

  const std::string_view group(negotiated);
  if (group != "X25519MLKEM768" && group != "SecP384r1MLKEM1024") {
    return {};
  }

  auto* cert = SSL_get0_peer_certificate(connection);
  if (!cert || SSL_get_verify_result(connection) != X509_V_OK) {
    return {};
  }

  for (const auto& [name, route] : routes_) {
    if (X509_cmp(cert, route.certificate.get()) == 0) {
      return name;
    }
  }

  return {};
}

}  // namespace quorumkit::transport
