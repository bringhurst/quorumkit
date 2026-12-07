#include "log_storage.hpp"

#include <braft/configuration_manager.h>
#include <braft/log_entry.h>

#include <algorithm>
#include <cctype>
#include <limits>
#include <optional>
#include <utility>
#include <vector>

#include "../configuration_record.hpp"
#include "../peer_lists.hpp"
#include "peer_id.hpp"

namespace quorumkit::braft::legacy {
namespace {

constexpr auto kMaxIndex = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());

std::error_code CorruptLog() { return std::make_error_code(std::errc::illegal_byte_sequence); }
std::error_code IoError() { return std::make_error_code(std::errc::io_error); }
std::error_code Invalid() { return std::make_error_code(std::errc::invalid_argument); }

std::optional<EntryKind> KindOf(::braft::EntryType type) {
  switch (type) {
    case ::braft::ENTRY_TYPE_NO_OP:
      return EntryKind::kNoOp;
    case ::braft::ENTRY_TYPE_DATA:
      return EntryKind::kData;
    case ::braft::ENTRY_TYPE_CONFIGURATION:
      return EntryKind::kConfiguration;
    default:
      return std::nullopt;
  }
}

struct ReleaseEntry {
  void operator()(::braft::LogEntry* entry) const { entry->Release(); }
};

using EntryRef = std::unique_ptr<::braft::LogEntry, ReleaseEntry>;

std::vector<std::string> Names(const std::vector<::braft::PeerId>* peers) {
  std::vector<std::string> result;
  if (peers) {
    result.reserve(peers->size());
    for (const auto& peer : *peers) {
      result.push_back(peer.to_string());
    }
  }

  return result;
}

bool ValidVoters(std::span<const std::string> names) {
  if (!detail::ValidPeers(names)) {
    return false;
  }

  return std::ranges::all_of(names, [](const auto& name) {
    const auto peer = DecodePeerId(name);
    return peer && peer->to_string() == name;
  });
}

std::error_code EncodeEntry(LogEntryView entry, std::size_t max_bytes, std::string& configuration) {
  if (entry.term == 0 || entry.term > kMaxIndex) {
    return Invalid();
  }

  if (entry.data.size() > max_bytes) {
    return std::make_error_code(std::errc::message_size);
  }

  if (entry.kind == EntryKind::kConfiguration) {
    if (!entry.data.empty() || entry.voters.empty() || !ValidVoters(entry.voters) || !ValidVoters(entry.old_voters)) {
      return Invalid();
    }

    return detail::EncodeConfiguration(entry.voters, entry.old_voters, max_bytes, configuration);
  }

  if (!entry.voters.empty() || !entry.old_voters.empty() ||
      (entry.kind != EntryKind::kData && (entry.kind != EntryKind::kNoOp || !entry.data.empty()))) {
    return Invalid();
  }

  return {};
}

class LegacyLog final : public LogStorage {
 public:
  LegacyLog(std::unique_ptr<::braft::LogStorage> log, std::size_t max_entry_bytes)
      : log_(std::move(log)), max_bytes_(max_entry_bytes) {}

  [[nodiscard]] std::error_code Open() {
    if (!log_) {
      return Invalid();
    }

    if (log_->init(&configurations_) != 0) {
      return IoError();
    }

    const auto first = log_->first_log_index();
    const auto last = log_->last_log_index();
    return first < 1 || last < first - 1 ? CorruptLog() : std::error_code{};
  }

  uint64_t FirstIndex() const override { return static_cast<uint64_t>(log_->first_log_index()); }
  uint64_t LastIndex() const override { return static_cast<uint64_t>(log_->last_log_index()); }

  std::optional<uint64_t> Term(uint64_t index) const override {
    if (!Contains(index)) {
      return std::nullopt;
    }

    const auto term = log_->get_term(static_cast<int64_t>(index));
    return term > 0 ? std::optional{static_cast<uint64_t>(term)} : std::nullopt;
  }

  std::optional<EntryKind> Kind(uint64_t index) const override {
    const auto entry = Fetch(index);
    return entry ? KindOf(entry->type) : std::nullopt;
  }

  std::error_code Read(uint64_t index, LogEntry& entry) const override {
    const auto found = Fetch(index);
    if (!found) {
      return Contains(index) ? CorruptLog() : std::make_error_code(std::errc::result_out_of_range);
    }

    const auto kind = KindOf(found->type);
    if (!kind) {
      return CorruptLog();
    }

    entry = {.term = static_cast<uint64_t>(found->id.term),
             .kind = *kind,
             .data = found->data.to_string(),
             .voters = {.peers = Names(found->peers), .old_peers = Names(found->old_peers)}};
    return Validate({.term = entry.term,
                     .kind = entry.kind,
                     .data = entry.data,
                     .voters = entry.voters.peers,
                     .old_voters = entry.voters.old_peers});
  }

  std::error_code Validate(LogEntryView entry) const override {
    std::string configuration;
    return EncodeEntry(entry, max_bytes_, configuration);
  }

  std::error_code ReplaceSuffix(uint64_t keep, std::span<const LogEntryView> entries) override {
    const auto first = FirstIndex();
    const auto last = LastIndex();
    if (keep < first - 1 || keep > last || entries.size() > kMaxIndex - keep ||
        entries.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
      return Invalid();
    }

    std::vector<scoped_refptr<::braft::LogEntry>> owned;
    std::vector<::braft::LogEntry*> append;
    owned.reserve(entries.size());
    append.reserve(entries.size());
    for (const auto& entry : entries) {
      std::string configuration;
      if (auto ec = EncodeEntry(entry, max_bytes_, configuration)) {
        return ec;
      }

      scoped_refptr<::braft::LogEntry> record = new ::braft::LogEntry;
      record->id = {static_cast<int64_t>(keep + append.size() + 1), static_cast<int64_t>(entry.term)};
      if (entry.kind == EntryKind::kConfiguration) {
        record->type = ::braft::ENTRY_TYPE_CONFIGURATION;
        butil::IOBuf bytes;
        if (bytes.append(configuration) != 0 || !::braft::parse_configuration_meta(bytes, record.get()).ok()) {
          return Invalid();
        }
      } else if (entry.kind == EntryKind::kData) {
        record->type = ::braft::ENTRY_TYPE_DATA;
        if (record->data.append(entry.data.data(), entry.data.size()) != 0) {
          return IoError();
        }
      } else {
        record->type = ::braft::ENTRY_TYPE_NO_OP;
      }

      append.push_back(record.get());
      owned.push_back(std::move(record));
    }

    if (keep < last) {
      if (log_->truncate_suffix(static_cast<int64_t>(keep)) != 0) {
        return IoError();
      }

      if (FirstIndex() != first || LastIndex() != keep) {
        return CorruptLog();
      }
    }

    ::braft::IOMetric metric;
    if (!append.empty() && log_->append_entries(append, &metric) != static_cast<int>(append.size())) {
      return IoError();
    }

    return FirstIndex() == first && LastIndex() == keep + append.size() ? std::error_code{} : CorruptLog();
  }

  std::error_code CompactPrefix(uint64_t first) override {
    if (first > kMaxIndex || first < FirstIndex()) {
      return Invalid();
    }

    const auto last = LastIndex();
    const auto index = static_cast<int64_t>(first);
    const int result = first > last + 1 ? log_->reset(index) : log_->truncate_prefix(index);
    if (result != 0) {
      return IoError();
    }

    return FirstIndex() == first && LastIndex() == std::max(last, first - 1) ? std::error_code{} : CorruptLog();
  }

 private:
  [[nodiscard]] bool Contains(uint64_t index) const { return index >= FirstIndex() && index <= LastIndex(); }

  [[nodiscard]] EntryRef Fetch(uint64_t index) const {
    if (!Contains(index)) {
      return {};
    }

    EntryRef entry(log_->get_entry(static_cast<int64_t>(index)));
    if (!entry || entry->id.index != static_cast<int64_t>(index) || entry->id.term <= 0) {
      return {};
    }

    return entry;
  }

  ::braft::ConfigurationManager configurations_;
  std::unique_ptr<::braft::LogStorage> log_;
  std::size_t max_bytes_;
};

}  // namespace

std::optional<LogStorageExtension> FindLogStorageExtension(std::string_view uri) {
  const auto separator = uri.find("://");
  if (separator == std::string_view::npos || uri.find('\0') != std::string_view::npos) {
    return std::nullopt;
  }

  butil::StringPiece protocol(uri.data(), separator);
  protocol.trim_spaces();
  if (protocol.empty() || protocol == "local") {
    return std::nullopt;
  }

  const auto* type = ::braft::log_storage_extension()->Find(protocol.as_string().c_str());
  if (!type) {
    return std::nullopt;
  }

  std::string parameter(uri.substr(separator + 3));
  std::erase_if(parameter, [](unsigned char ch) { return std::isspace(ch) != 0; });
  return LogStorageExtension{.type = type, .parameter = std::move(parameter)};
}

std::unique_ptr<LogStorage> OpenLegacyLog(std::unique_ptr<::braft::LogStorage> log, std::size_t max_entry_bytes,
                                          std::error_code& ec) {
  auto opened = std::make_unique<LegacyLog>(std::move(log), max_entry_bytes);
  ec = opened->Open();
  if (ec) {
    return {};
  }

  return opened;
}

}  // namespace quorumkit::braft::legacy
