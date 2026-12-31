// The part count comes from the source length. Hash the same ordered
// bytes in both directions without allocating space for a whole file set.
#pragma once

#include <openssl/evp.h>

#include <memory>
#include <stdexcept>

#include "protection.hpp"

namespace quorumkit::backup::detail {

class DigestStream {
 public:
  DigestStream() : context_(EVP_MD_CTX_new(), EVP_MD_CTX_free) {
    if (!context_) throw std::bad_alloc();
    if (EVP_DigestInit_ex2(context_.get(), EVP_sha3_512(), nullptr) != 1) {
      throw std::runtime_error("Cannot start archive digest");
    }
  }

  void Add(std::string_view bytes) {
    if (EVP_DigestUpdate(context_.get(), bytes.data(), bytes.size()) != 1) {
      throw std::runtime_error("Cannot extend archive digest");
    }
  }

  Digest Finish() {
    Digest digest;
    unsigned size = 0;
    if (EVP_DigestFinal_ex(context_.get(), digest.data(), &size) != 1 || size != digest.size()) {
      throw std::runtime_error("Cannot finish archive digest");
    }
    return digest;
  }

 private:
  std::unique_ptr<EVP_MD_CTX, decltype(&EVP_MD_CTX_free)> context_;
};

}  // namespace quorumkit::backup::detail
