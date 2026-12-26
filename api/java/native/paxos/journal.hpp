#pragma once

#include <optional>
#include <utility>
#include <vector>

#include "quorumkit/paxos/driver.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos::java {

// Can Java save only the last vote from a takeover? The first batch
// may be a promise or the base for that vote. Pass every save to the
// owner in order. A directory owner does its own I/O inside the driver.
class StagedJournal final : public Journal {
 public:
  Journal& Open(bytes::Reader& in) {
    switch (in.Byte()) {
      case 0:
        in.End();
        return *this;
      case 1: {
        Cursor cursor{in.Number(), in.Number(), in.Number(4)};
        if (!quorumkit_paxos_cursor_valid(cursor)) {
          throw bytes::InvalidPacket();
        }

        saved_.emplace(Contents{cursor, in.Bytes(kMaxGenerationBytes + kMaxFamilyOverhead), in.Bytes(cursor.bytes)});
        in.End();
        return *this;
      }
      case 2: {
        auto path = in.Bytes();
        in.End();
        if (path.empty() || path.find('\0') != std::string::npos) {
          throw bytes::InvalidPacket();
        }

        return directory_.emplace(path);
      }
      default:
        throw bytes::InvalidPacket();
    }
  }

  std::optional<Contents> Load() override { return std::exchange(saved_, std::nullopt); }

  void Save(Update update) override { updates_.push_back(std::move(update)); }

  void Write(bytes::Writer& out) {
    out.Count(updates_.size());
    for (const auto& update : updates_) {
      out.Long(update.next.base);
      out.Long(update.next.sequence);
      out.Count(update.next.bytes);
      out.Bytes(update.data);
    }

    updates_.clear();
  }

 private:
  std::optional<DirectoryJournal> directory_;
  std::optional<Contents> saved_;
  std::vector<Update> updates_;
};

}  // namespace quorumkit::paxos::java
