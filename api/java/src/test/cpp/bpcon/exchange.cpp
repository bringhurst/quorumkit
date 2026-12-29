#include "../exchange.hpp"

#include <fcntl.h>

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "pair.h"
#include "quorumkit/bpcon.h"
#include "quorumkit/bpcon/voter.hpp"
#include "storage/file.hpp"
#include "vector.h"

namespace {
namespace bp = quorumkit::bpcon;
namespace fs = std::filesystem;
namespace storage = quorumkit::storage;

// Java enrolled D and saved one approval. Take the same lock before
// reading D's notebook. Only replace the image after syncing the new one.
class Desk final : public bp::Identity {
 public:
  Desk(const bp::PublicKey& key, const TestSigner& signer) : Identity(key), signer_(signer) {}

 private:
  std::optional<std::vector<uint8_t>> Load() override {
    assert(!storage::SyncDirectory(directory_.Get()));
    assert(fs::file_size("D/enrolled") == 0);

    const auto size = fs::file_size("D/image");
    assert(size > 0 && size <= QUORUMKIT_BPCON_MAX_IMAGE);

    std::vector<uint8_t> image(size);
    read_vector("D/image", image.data(), image.size());
    return image;
  }

  void Save(std::span<const uint8_t> image) override {
    storage::File next(open("D/next", O_WRONLY | O_CREAT | O_EXCL, 0600));
    assert(next.Get() >= 0);
    assert(!storage::WriteAll(next.Get(), {reinterpret_cast<const char*>(image.data()), image.size()}));
    assert(!storage::SyncFile(next.Get()));

    fs::rename("D/next", "D/image");
    assert(!storage::SyncDirectory(directory_.Get()));
  }

  bp::Signature Sign(std::span<const uint8_t> text) override {
    bp::Signature signature;
    sign_pair(&signer_, text.data(), text.size(), signature.data());
    return signature;
  }

  const TestSigner& signer_;
  storage::File directory_{open("D", O_RDONLY | O_DIRECTORY)};
};

bp::Approval ReadApproval(const char* path) {
  std::array<uint8_t, 1 + bp::Signature{}.size()> bytes;
  read_vector(path, bytes.data(), bytes.size());

  bp::Approval approval;
  approval.peer = bytes.front();
  std::copy(bytes.begin() + 1, bytes.end(), approval.signature.begin());

  return approval;
}

// Lamport, Byzantizing Paxos by Refinement, sections 5 and 6.1. A, B
// and C approved Steve. D can still vote with them in ballot 258.
void Vote() {
  read_book();
  bp::Drawing book{"book", 7, {}, 3};
  for (const auto& key : kRoster) {
    std::ranges::copy(key, book.voters.emplace_back().begin());
  }

  bp::PublicKey key;
  std::unique_ptr<TestSigner, decltype(&free_signer)> signer(test_signer(3, key.data()), free_signer);
  assert(key == book.voters.at(3));

  Desk desk(key, *signer);
  auto d = bp::Voter::Reopen(book, desk, [](const bp::Drawing&, std::string_view) { return false; });
  const auto status = d.GetStatus();
  assert(status.floor == 258 && status.last_approval == 258 && status.approval_count == 1 && status.last_vote == 0);
  assert(std::get<bp::Refusal>(d.Prepare(258)) == bp::Refusal::kNotAllowed);

  // Wait for Java to try the lock while D is open here.
  std::cout << 'D' << std::flush;
  assert(std::cin.get() == 'D');

  const std::array approvals{ReadApproval("approval-0"), ReadApproval("approval-1"), ReadApproval("approval-2")};
  assert(std::get<bp::Refusal>(d.Cast({258, "Steve"}, approvals)) == bp::Refusal::kInvalidEvidence);
  const auto vote = std::get<bp::Vote>(d.Cast({258, std::string("Steve\0", 6)}, approvals));

  std::ofstream out("vote", std::ios::binary);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  out.write(reinterpret_cast<const char*>(vote.text.data()), vote.text.size());
  out.write(reinterpret_cast<const char*>(vote.signature.data()), vote.signature.size());
  out.close();
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  const std::string_view turn(argv[1]);
  assert(turn == "locked" || turn == "vote");
  quorumkit::test::WithLock("D/lock", turn == "locked", Vote);
}
