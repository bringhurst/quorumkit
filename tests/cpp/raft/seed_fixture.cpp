// The archive worker exits with the source site offline. Give the host
// the independent approval ticket and the private workspace only.
#include <cstdlib>
#include <fstream>

#include "child_process.hpp"
#include "recovery_book.hpp"

namespace {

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
  auto worker = recovery::Claim::Create(path, approval, kBudget);
  worker.Download(kKey, *site, kBudget, Wait(), CheckSource);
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
