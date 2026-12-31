// Which position belongs to the new fee book? Start an isolated voter
// with Alice's checked application state. Its opening entry determines
// the first cut. Close it and check a fresh restore before publication.
#pragma once

#include "recovery.hpp"

namespace quorumkit::backup::recovery {

struct SeedRequest {
  std::string group;
  std::string peer;
  std::string format;
  Budget budget;
};

struct SeedReceipt {
  std::string source_group;
  raft::LogPosition source;
  std::string target_group;
  raft::LogPosition target;
};

// No peer or client routes exist during import. The caller checks the
// application and saved results twice, first on Source and then on the
// bytes from Reopen. Each view lasts until the next call or close.
class Seed final {
 public:
  enum class Mode { kCreate, kResume };

  Seed(Claim claim, SeedRequest request);
  Seed(const Seed&) = delete;
  Seed& operator=(const Seed&) = delete;

  const raft::peer::ImageView& Source() const { return source_.view; }
  void Begin(Mode mode);
  void Build();
  std::string_view Reopen();
  SeedReceipt Publish();

  // Read the completed import without opening the voter or changing its log.
  struct Publication {
    SeedReceipt receipt;
    Digest book;
  };
  static Publication Published(const Claim& owner);

 private:
  enum class Step { kSource, kBuild, kReopen, kPublish, kClosed };
  void Enter(Step expected);
  std::unique_ptr<raft::peer::Endpoint> Open(bool create) const;
  void RequireImage(const raft::peer::Candidate& image) const;
  void RequireOwner() const;
  std::string Mark(std::string_view phase, raft::LogPosition position = {}) const;

  Claim claim_;
  SeedRequest request_;
  raft::peer::Generation source_;
  Digest source_digest_;
  Step step_ = Step::kSource;
  bool published_ = false;
  std::unique_ptr<raft::peer::Endpoint> voter_;
};

}  // namespace quorumkit::backup::recovery
