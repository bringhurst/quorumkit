#include "protection.hpp"

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <climits>
#include <memory>
#include <stdexcept>

#include "record_io.hpp"

namespace quorumkit::backup {
namespace {

// Version 1 uses AES-256-GCM with a 96-bit random nonce and a full
// 128-bit tag. Keep this key separate from peer and signing identities.
constexpr std::string_view kHeader = "QKBP\x01";
constexpr size_t kNonce = 12;
constexpr size_t kTag = 16;
static_assert(kOverhead == kHeader.size() + kNonce + kTag);

void Require(int success) {
  if (success != 1) throw std::runtime_error("Archive protection failed");
}

const unsigned char* Bytes(std::string_view data) { return reinterpret_cast<const unsigned char*>(data.data()); }

using Context = std::unique_ptr<EVP_CIPHER_CTX, decltype(&EVP_CIPHER_CTX_free)>;

Context Begin(const Key& name, Protection protection, const unsigned char* nonce, bool encrypt) {
  if (protection.reference.empty() || protection.reference.size() > 256) {
    throw std::invalid_argument("Invalid archive key reference");
  }

  // Length prefixes separate the names. A manifest and part zero get
  // different associated data even if their contents happen to match.
  bytes::Writer aad;
  aad.data = kHeader;
  aad.Bytes(protection.reference);
  aad.Bytes(name.instance);
  aad.Bytes(name.job);
  aad.Byte(name.part.has_value());
  if (name.part) aad.Long(*name.part);

  Context context(EVP_CIPHER_CTX_new(), EVP_CIPHER_CTX_free);
  if (!context) throw std::bad_alloc();
  Require(EVP_CipherInit_ex2(context.get(), EVP_aes_256_gcm(), protection.key.data(), nonce, encrypt, nullptr));
  int written = 0;
  Require(EVP_CipherUpdate(context.get(), nullptr, &written, Bytes(aad.data), static_cast<int>(aad.data.size())));
  return context;
}

void Transform(EVP_CIPHER_CTX* context, std::string_view data, char* output) {
  if (data.empty()) return;
  int written = 0;
  Require(EVP_CipherUpdate(context, reinterpret_cast<unsigned char*>(output), &written, Bytes(data),
                           static_cast<int>(data.size())));
  if (written != static_cast<int>(data.size())) throw std::runtime_error("Unexpected archive object size");
}

void Finish(EVP_CIPHER_CTX* context) {
  unsigned char last[EVP_MAX_BLOCK_LENGTH];
  int count = 0;
  Require(EVP_CipherFinal_ex(context, last, &count));
  if (count != 0) throw std::runtime_error("Unexpected archive trailer");
}

}  // namespace

Digest Hash(std::string_view data) {
  Digest digest;
  size_t size = 0;
  Require(EVP_Q_digest(nullptr, "SHA3-512", nullptr, data.data(), data.size(), digest.data(), &size));
  if (size != digest.size()) throw std::runtime_error("Unexpected archive digest size");
  return digest;
}

std::string Seal(const Key& name, Protection protection, std::string_view plaintext) {
  // The object limit also keeps the EVP count in the range of int.
  if (plaintext.size() > INT_MAX - kOverhead) throw std::length_error("Archive object too large");
  ValidateKey(name, plaintext.size() + kOverhead);
  std::array<unsigned char, kNonce> nonce;
  Require(RAND_bytes(nonce.data(), nonce.size()));
  auto context = Begin(name, protection, nonce.data(), true);

  std::string object(kHeader);
  object.append(reinterpret_cast<const char*>(nonce.data()), nonce.size());
  object.resize(plaintext.size() + kOverhead);
  Transform(context.get(), plaintext, object.data() + kHeader.size() + kNonce);
  Finish(context.get());
  Require(EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_GET_TAG, kTag, object.data() + object.size() - kTag));
  return object;
}

std::string Unseal(const Key& name, Protection protection, std::string_view object) {
  ValidateKey(name, object.size());
  if (object.size() < kOverhead || !object.starts_with(kHeader)) throw std::runtime_error("Invalid archive object");
  object.remove_prefix(kHeader.size());
  auto context = Begin(name, protection, Bytes(object), false);
  object.remove_prefix(kNonce);
  std::string tag(object.substr(object.size() - kTag));
  object.remove_suffix(kTag);
  Require(EVP_CIPHER_CTX_ctrl(context.get(), EVP_CTRL_GCM_SET_TAG, kTag, tag.data()));

  // EVP writes before checking the tag. No parser or application gets
  // these bytes until Final succeeds. Discard them on every failure.
  std::string plaintext(object.size(), '\0');
  try {
    Transform(context.get(), object, plaintext.data());
    Finish(context.get());
  } catch (...) {
    OPENSSL_cleanse(plaintext.data(), plaintext.size());
    throw;
  }
  return plaintext;
}

}  // namespace quorumkit::backup
