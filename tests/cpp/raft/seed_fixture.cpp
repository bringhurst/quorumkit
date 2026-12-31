// The archive worker exits with the source site offline. Give the host
// the independent approval ticket and the private workspace only.
#include <cstdlib>
#include <fstream>

#include "child_process.hpp"
#include "recovery_book.hpp"

namespace {

// Count only the recovery worker's reads. Publication has already done
// its own read-back. Both learners start after the site disappears.
class RecoveryReads final : public quorumkit::backup::Destination {
 public:
  explicit RecoveryReads(Destination& site) : site_(site) {}

  quorumkit::backup::Creation Create(const quorumkit::backup::Key&, uint64_t, const quorumkit::backup::SourceRead&,
                                     quorumkit::backup::Deadline) override {
    throw std::logic_error("Recovery reader attempted a write");
  }

  void Open(const quorumkit::backup::Key& key, uint64_t size, const quorumkit::backup::Sink& write,
            quorumkit::backup::Deadline deadline) override {
    assert(key.instance == "district-2026" && key.job == "morning");
    if (key.part) {
      assert(*key.part == 0 && manifests == 1);
      ++parts;
    } else {
      ++manifests;
    }
    site_.Open(key, size, write, deadline);
  }

  int manifests = 0;
  int parts = 0;

 private:
  Destination& site_;
};

void Prepare(const std::filesystem::path& root) {
  using namespace drill;
  const auto approval = Approve(root);
  const auto path = Private(root / "restore");
  const auto ticket = approval.Issue(path);
  std::ofstream out(root / "ticket", std::ios::binary);
  out.exceptions(std::ios::badbit | std::ios::failbit);
  out.write(reinterpret_cast<const char*>(ticket.decision.data()), ticket.decision.size());
  out.close();

  auto site = backup::Directory(root / "site");
  RecoveryReads reads(*site);
  auto worker = recovery::Claim::Create(path, approval, kBudget);
  worker.Download(kKey, reads, kBudget, Wait(), CheckSource);
  assert(reads.manifests == 1 && reads.parts == 1);
  fs::remove_all(root / "site");
  fs::remove_all(root / "receipts");
}

}  // namespace

int main(int argc, char** argv) {
  namespace fs = std::filesystem;
  if (argc == 3 && std::string_view(argv[1]) == "--prepare") {
    assert(fs::is_empty(argv[2]));
    Prepare(argv[2]);
    return 0;
  }

  assert(argc == 2);
  auto name = (fs::temp_directory_path() / "seed-host.XXXXXX").string();
  assert(mkdtemp(name.data()));
  Prepare(name);
  quorumkit::braft::test::RunChild(argv[1], {name});
  fs::remove_all(name);
}
