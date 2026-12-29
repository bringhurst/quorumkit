#pragma once

#include <openssl/evp.h>

#include <array>
#include <cassert>
#include <compare>
#include <cstdint>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace caption {

// Can B's signature turn one honest vote into a decision? Keep
// the whole history, even after a newer ballot replaces the vote on
// disk. Rebuild every byte from the test's own view of the drawing.
// See Byzantizing Paxos by Refinement, sections 5 and 6.1.
using Peer = uint8_t;
constexpr Peer A = 0, B = 1, C = 2, D = 3;
constexpr uint8_t kApproval = 1, kVote = 2, kReport = 3, kDisk = 4;

struct Choice {
  uint64_t round;
  std::string name;
  auto operator<=>(const Choice&) const = default;
};

struct Signature {
  Peer signer;
  std::array<uint8_t, 64 + 3309> bytes;
};

struct Book {
  uint64_t floor = 0;
  std::optional<Choice> vote;
  std::vector<Choice> approvals;
};

struct Page {
  Book book;
  std::string text;
  Signature signature;
};

inline std::string Number(uint64_t value, int width) {
  std::string bytes(width, 0);
  for (int i = width - 1; i >= 0; --i) {
    bytes[i] = static_cast<char>(value & 255);
    value >>= 8;
  }
  assert(!value);
  return bytes;
}

inline std::string Entry(const Choice& choice) {
  return Number(choice.round, 8) + Number(choice.name.size(), 2) + choice.name;
}

// Only B may invent a statement. Everyone's signatures must check,
// even on a page that no honest voter would write.
class History {
 public:
  explicit History(std::string keys) : keys_(std::move(keys)) {
    assert(keys_.size() == 4 * kKeySize);
    for (size_t start = 0; start < keys_.size(); start += kKeySize) {
      std::array<uint8_t, 64> digest;
      unsigned int size = 0;
      assert(EVP_Digest(keys_.data() + start, kKeySize, digest.data(), &size, EVP_sha3_512(), nullptr) == 1);
      assert(size == digest.size());
      labels_.append(reinterpret_cast<const char*>(digest.data()), digest.size());
    }
  }

  std::string Body(uint8_t kind, const Choice& choice) const { return Header(kind, choice.round) + choice.name; }

  std::string Report(Peer p, const Book& book) const {
    return Header(kReport, book.floor) + Columns(book) + Number(p, 1);
  }

  std::string Disk(Peer p, const Book& book) const {
    return Number(p, 1) + Number(book.approvals.size(), 1) + Header(kDisk, book.floor) + Columns(book);
  }

  const Book& Last(Peer p) const { return latest_.at(p); }

  // Count potential choices at publication, before anybody relays a
  // signature. B can give the third vote to either pair at any time.
  void Save(Peer p, Book book, std::string_view image, const std::string& text) {
    assert(p != B && image == Disk(p, book));
    if (book.floor < Last(p).floor) {
      regressed_ = true;
    }

    latest_.at(p) = book;
    saved_.insert(text);

    if (book.vote) {
      auto& voters = votes_[*book.vote];
      voters.insert(p);
      if (voters.size() >= 2) {
        possible_.insert(book.vote->name);
      }
    }
  }

  bool Authentic(const std::string& text, const Signature& signature) const {
    const Peer p = signature.signer;
    if (p > D || text.empty() || text.back() != p || (p != B && !saved_.contains(text))) {
      return false;
    }

    const auto* key = reinterpret_cast<const uint8_t*>(keys_.data()) + kKeySize * p;
    const auto* proof = signature.bytes.data();
    return Signed("ED25519", key, 32, text, proof, 64) && Signed("ML-DSA-65", key + 32, 1952, text, proof + 64, 3309);
  }

  // The experiment starts with a blank prepare and has only two
  // ballots. The only positive prior ballot the coordinator can cite is 1.
  bool Allows(const Choice& choice, uint64_t prior, const std::vector<Page>& pages) const {
    if (prior >= choice.round || choice.round > 2 || (choice.name != "Steve" && choice.name != "Shirley")) {
      return false;
    }

    std::set<Peer> seen;
    int blank = 0;
    int fits = 0;
    int backs = 0;
    for (const auto& page : pages) {
      const Peer p = page.signature.signer;
      const auto& row = page.book;
      if (!seen.insert(p).second || row.floor != choice.round || page.text != Report(p, row) ||
          !Authentic(page.text, page.signature)) {
        return false;
      }

      if (row.vote && (row.vote->round != 1 || choice.round != 2)) {
        return false;
      }
      blank += !row.vote;
      fits += !row.vote || row.vote->name == choice.name;

      std::set<std::string> names;
      for (const auto& approval : row.approvals) {
        if (approval.round != 1 || choice.round != 2 || !names.insert(approval.name).second) {
          return false;
        }
      }
      backs += names.contains(choice.name);
    }
    return prior == 0 ? blank >= 3 : fits >= 3 && backs >= 2;
  }

  bool Matches(uint8_t kind, const Choice& choice, const std::vector<Signature>& proof) const {
    int previous = -1;
    for (const Signature& signature : proof) {
      if (signature.signer <= previous || !Authentic(Body(kind, choice) + Number(signature.signer, 1), signature)) {
        return false;
      }
      previous = signature.signer;
    }
    return proof.size() >= 3;
  }

  bool Learned(const Choice& choice, const std::vector<Signature>& proof) const {
    const auto saved = votes_.find(choice);
    return saved != votes_.end() && saved->second.size() >= 2 && Matches(kVote, choice, proof);
  }

  bool Regressed() const { return regressed_; }
  bool Conflict() const { return possible_.size() > 1; }

 private:
  static constexpr size_t kKeySize = 32 + 1952;

  static bool Signed(const char* algorithm, const uint8_t* key, size_t size, const std::string& text,
                     const uint8_t* signature, size_t length) {
    EVP_PKEY* voter = EVP_PKEY_new_raw_public_key_ex(nullptr, algorithm, nullptr, key, size);
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    assert(voter && context && EVP_DigestVerifyInit(context, nullptr, nullptr, nullptr, voter) == 1);

    const auto* data = reinterpret_cast<const uint8_t*>(text.data());
    const bool ok = EVP_DigestVerify(context, signature, length, data, text.size()) == 1;
    EVP_MD_CTX_free(context);
    EVP_PKEY_free(voter);
    return ok;
  }

  std::string Header(uint8_t kind, uint64_t round) const {
    return "QuorumKit/BPCon/2/voter/" + Number(kind, 1) + Number(4, 1) + "book" + Number(7, 8) + Number(4, 1) +
           labels_ + Number(3, 8) + Number(round, 8);
  }

  static std::string Columns(const Book& book) {
    std::string fields = Number(book.vote.has_value(), 1);
    if (book.vote) {
      fields += Entry(*book.vote);
    }
    for (const auto& approval : book.approvals) {
      fields += Entry(approval);
    }
    return fields;
  }

  std::string keys_;
  std::string labels_;
  std::array<Book, 4> latest_;
  std::set<std::string> saved_;
  std::map<Choice, std::set<Peer>> votes_;
  std::set<std::string> possible_;
  bool regressed_ = false;
};

}  // namespace caption
