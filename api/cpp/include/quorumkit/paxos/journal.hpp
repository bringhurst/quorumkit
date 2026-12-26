#pragma once

#include <atomic>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

#include "quorumkit/paxos.h"

namespace quorumkit::paxos {

// B wrote a promise and lost power during the next vote. What can B
// read back? The cursor names one complete base and the published prefix
// of its segment. Keep both until the next publication survives a crash.
// See Paxos Made Simple, section 2.5.
class Journal {
 public:
  using Cursor = quorumkit_paxos_cursor;

  struct Contents {
    Cursor cursor;
    std::string base;
    std::string segment;
  };

  struct Update {
    Cursor next;
    std::string data;

    // Replace the base and start an empty segment. All other saves
    // append one batch at the previous cursor's byte count.
    bool StartsBase() const { return next.bytes == 0; }
  };

  virtual ~Journal() = default;

  // Return no contents only for an empty store. Throw on a missing
  // publication, damage or an I/O error. Never choose an older base.
  virtual std::optional<Contents> Load() = 0;

  // Publish the data and cursor together. On failure throw and reload
  // before any further save. The last update may already be durable.
  virtual void Save(Update update) = 0;

 private:
  template <class Storage>
  friend struct StoreLease;
  std::atomic_flag open_ = ATOMIC_FLAG_INIT;
};

// Keep the same object across simulated crashes. Process exit loses it.
class MemoryJournal final : public Journal {
 public:
  std::optional<Contents> Load() override { return saved_; }
  void Save(Update update) override;

 private:
  std::optional<Contents> saved_;
};

// Lock an existing private directory until destruction. Start with an
// empty directory for a new voter. Use a local filesystem with flock,
// atomic rename and durable file and directory sync. The host must rule
// out rollback, replacement of the directory and other copies of B.
class DirectoryJournal final : public Journal {
 public:
  explicit DirectoryJournal(const std::filesystem::path& directory);
  ~DirectoryJournal() override;

  std::optional<Contents> Load() override;
  void Save(Update update) override;

 private:
  class State;
  std::unique_ptr<State> state_;
};

}  // namespace quorumkit::paxos
