#include "group.hpp"

#include <utility>

#include "pages.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos {
namespace {

constexpr std::string_view kFamilyPrefix = "Set";

bytes::Writer Start(const Group& group) {
  if (group.name.empty() || group.name.size() > kMaxGroupBytes || group.peer >= group.size) {
    throw std::invalid_argument("Invalid Paxos group or peer");
  }

  if (group.checkpoint_format && (group.Format().empty() || group.Format().size() > kMaxFormatBytes)) {
    throw std::invalid_argument("Invalid Paxos checkpoint format");
  }

  bytes::Writer out;
  out.Bytes(group.name);
  out.Long(group.size);
  return out;
}

void WriteSets(bytes::Writer& out, const std::vector<uint64_t>& masks) {
  out.Count(masks.size());
  for (uint64_t mask : masks) {
    out.Long(mask);
  }
}

}  // namespace

Group::Group(Options options)
    : name(std::move(options.group)),
      peer(options.peer),
      size(options.quorum.size),
      checkpoint_format(std::move(options.checkpoint_format)),
      counts_(options.quorum) {
  auto out = Start(*this);
  if (!quorumkit_paxos_valid(counts_)) {
    throw std::invalid_argument("Invalid Paxos counts");
  }

  out.Long(counts_.prepare_count);
  out.Long(counts_.accept_count);
  identity = std::move(out.data);
}

Group::Group(FamilyOptions options)
    : name(std::move(options.group)),
      peer(options.peer),
      size(options.size),
      checkpoint_format(std::move(options.checkpoint_format)) {
  auto out = Start(*this);
  sets_.reset(quorumkit_paxos_families_create(size, options.prepares.data(), options.prepares.size(),
                                              options.accepts.data(), options.accepts.size()));
  if (!sets_) {
    throw std::invalid_argument("Invalid Paxos voting sets");
  }

  // Each table replaces one 64-bit count in the original header.
  const auto before = out.data.size();
  WriteSets(out, options.prepares);
  WriteSets(out, options.accepts);

  overhead = kFamilyPrefix.size() + (out.data.size() - before) - 2 * sizeof(uint64_t);
  identity = std::move(out.data);
}

std::string_view Group::Format() const {
  return checkpoint_format ? std::string_view(*checkpoint_format) : std::string_view{};
}

std::string Group::Version(std::string_view format) const {
  std::string version(sets_ ? kFamilyPrefix : "");
  version.append(format);
  return version;
}

bool Group::Prepared(const std::map<Peer, Row>& promises) const {
  if (!sets_) {
    return quorumkit_paxos_prepare_full(counts_, promises.size());
  }

  uint64_t mask = 0;
  for (const auto& reply : promises) {
    mask |= uint64_t{1} << reply.first;
  }

  return quorumkit_paxos_families_prepared(sets_.get(), mask);
}

Peer Group::Select(Ballot ballot, std::span<const quorumkit_paxos_promise> replies) const {
  Peer source;
  const bool selected =
      sets_ ? quorumkit_paxos_families_select(sets_.get(), ballot, replies.data(), replies.size(), &source)
            : quorumkit_paxos_select(counts_, ballot, replies.data(), replies.size(), &source);
  if (!selected) {
    throw std::logic_error("Invalid Paxos prepare certificate");
  }

  return source;
}

bool Group::Learned(uint64_t votes) const {
  return sets_ ? quorumkit_paxos_families_learned(sets_.get(), votes) : quorumkit_paxos_learned(counts_, votes);
}

}  // namespace quorumkit::paxos
