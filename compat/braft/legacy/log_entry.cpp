#include "log_entry.hpp"

#include <braft/configuration_manager.h>

#include <algorithm>
#include <cerrno>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "../configuration_record.hpp"
#include "peer_id.hpp"

namespace braft {
namespace {

namespace compat = quorumkit::braft;

std::unique_ptr<std::vector<PeerId>> DecodePeers(const std::vector<std::string>& names) {
  auto peers = std::make_unique<std::vector<PeerId>>();
  peers->reserve(names.size());
  for (const auto& name : names) {
    auto peer = compat::legacy::DecodePeerId(name);
    if (!peer) {
      return {};
    }

    peers->push_back(std::move(*peer));
  }

  return peers;
}

std::vector<std::string> EncodePeers(const std::vector<PeerId>* peers) {
  std::vector<std::string> names;
  if (peers) {
    names.reserve(peers->size());
    for (const auto& peer : *peers) {
      names.push_back(peer.to_string());
    }
  }

  return names;
}

}  // namespace

LogEntry::LogEntry() : type(ENTRY_TYPE_UNKNOWN), peers(nullptr), old_peers(nullptr) {}

LogEntry::~LogEntry() {
  delete peers;
  delete old_peers;
}

butil::Status parse_configuration_meta(const butil::IOBuf& data, LogEntry* entry) {
  if (!entry || data.size() > std::numeric_limits<int>::max()) {
    return {EINVAL, "Invalid configuration record"};
  }

  quorumkit::VoterConfiguration voters;
  if (auto error = compat::detail::DecodeConfiguration(data.to_string(), voters)) {
    return {error.value(), "Invalid configuration record"};
  }

  auto peers = DecodePeers(voters.peers);
  auto old_peers = voters.old_peers.empty() ? nullptr : DecodePeers(voters.old_peers);
  if (!peers || (!voters.old_peers.empty() && !old_peers)) {
    return {EINVAL, "Invalid peer in configuration record"};
  }

  delete entry->peers;
  delete entry->old_peers;
  entry->peers = peers.release();
  entry->old_peers = old_peers.release();
  return {};
}

butil::Status serialize_configuration_meta(const LogEntry* entry, butil::IOBuf& data) {
  if (!entry || !entry->peers || entry->peers->empty()) {
    return {EINVAL, "Missing configuration voters"};
  }

  std::string bytes;
  if (auto error = compat::detail::EncodeConfiguration(EncodePeers(entry->peers), EncodePeers(entry->old_peers),
                                                       std::numeric_limits<int>::max(), bytes)) {
    return {error.value(), "Could not encode configuration record"};
  }

  if (data.append(bytes) != 0) {
    return {ENOMEM, "Could not append configuration record"};
  }

  return {};
}

int ConfigurationManager::add(const ConfigurationEntry& entry) {
  if (!_configurations.empty() && entry.id.index <= _configurations.back().id.index) {
    return -1;
  }

  _configurations.push_back(entry);
  return 0;
}

void ConfigurationManager::truncate_prefix(int64_t first_index_kept) {
  while (!_configurations.empty() && _configurations.front().id.index < first_index_kept) {
    _configurations.pop_front();
  }
}

void ConfigurationManager::truncate_suffix(int64_t last_index_kept) {
  while (!_configurations.empty() && _configurations.back().id.index > last_index_kept) {
    _configurations.pop_back();
  }
}

void ConfigurationManager::set_snapshot(const ConfigurationEntry& snapshot) {
  if (snapshot.id >= _snapshot.id) {
    _snapshot = snapshot;
  }
}

void ConfigurationManager::get(int64_t last_included_index, ConfigurationEntry* entry) {
  const auto next = std::ranges::upper_bound(_configurations, last_included_index, {},
                                             [](const auto& item) { return item.id.index; });
  *entry = next == _configurations.begin() ? _snapshot : *std::prev(next);
}

const ConfigurationEntry& ConfigurationManager::last_configuration() const {
  return _configurations.empty() ? _snapshot : _configurations.back();
}

}  // namespace braft

namespace quorumkit::braft::legacy {

int DecodeEntry(const StoredLogRecord& record, int64_t index, scoped_refptr<::braft::LogEntry>& entry) {
  entry = new ::braft::LogEntry;
  entry->id = {index, record.term};
  switch (record.type) {
    case EntryType::kNoOp:
      entry->type = ::braft::ENTRY_TYPE_NO_OP;
      return 0;
    case EntryType::kData:
      entry->type = ::braft::ENTRY_TYPE_DATA;
      return entry->data.append(record.payload) == 0 ? 0 : ENOMEM;
    case EntryType::kConfiguration: {
      entry->type = ::braft::ENTRY_TYPE_CONFIGURATION;
      butil::IOBuf configuration;
      if (configuration.append(record.payload) != 0) {
        return ENOMEM;
      }

      return ::braft::parse_configuration_meta(configuration, entry.get()).error_code();
    }
  }

  return EILSEQ;
}

}  // namespace quorumkit::braft::legacy
