#pragma once

#include <map>
#include <span>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos {

struct Row;

// B and E answer. Is that enough? Check one fixed policy for the
// whole log. Put the same policy bytes in every disk and packet header.
// See Flexible Paxos, section 4.3.
class Group {
 public:
  Group(Options options);
  Group(FamilyOptions options);

  std::string_view Format() const;
  std::string Version(std::string_view format) const;
  std::string ArchivePolicy() const;
  bool Prepared(const std::map<Peer, Row>& promises) const;
  Peer Select(Ballot ballot, std::span<const quorumkit_paxos_promise> replies) const;
  bool Learned(uint64_t votes) const;

  std::string name;
  Peer peer;
  uint64_t size;
  std::optional<std::string> checkpoint_format;
  std::string identity;
  size_t overhead = 0;

 private:
  quorumkit_paxos_configuration counts_{};
  std::unique_ptr<quorumkit_paxos_families, decltype(&quorumkit_paxos_families_destroy)> sets_{
      nullptr, quorumkit_paxos_families_destroy};
};

}  // namespace quorumkit::paxos
