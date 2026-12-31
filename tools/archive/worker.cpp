// Can Alice check an archived fee after losing the voter and queue?
// Keep the inventory, recovery key and authorization outside that site.
// This process never opens a voter or chooses a replacement group.
#include <charconv>
#include <csignal>
#include <iostream>

#include "application.hpp"
#include "expiry.hpp"
#include "recovery.hpp"

namespace quorumkit::backup::worker {
namespace {

using Args = std::span<char*>;

constexpr std::string_view kUsage = R"(Usage: quorumkit-archive ACTION ARGS
  list    INVENTORY SITE INSTANCE GROUP
  status  INVENTORY SITE INSTANCE GROUP JOB
  preview INVENTORY SITE INSTANCE GROUP NOW_MS [hold:JOB | restore:JOB]...
  publish INVENTORY SITE INSTANCE GROUP JOB QUEUE FORMAT MINIMUM CAPTURE_MS LIMIT RESERVE STORE KEY_ID KEY_FILE CHECK
  cancel  INVENTORY SITE INSTANCE GROUP JOB QUEUE FORMAT MINIMUM CAPTURE_MS LIMIT RESERVE STORE KEY_ID KEY_FILE
  verify  INVENTORY SITE INSTANCE GROUP JOB MANIFEST STORE KEY_ID KEY_FILE CHECK
  plan    INVENTORY SITE INSTANCE GROUP JOB MANIFEST WORK NEW_INSTANCE NEW_GROUP A B C OWNER GENERATION AUTH FENCES LOSSES
  claim   as for plan, then DECISION LIMIT RESERVE
  restore WORK OWNER GENERATION DECISION LIMIT RESERVE STORE KEY_ID KEY_FILE CHECK

Use separate private directories for INVENTORY, QUEUE, STORE and WORK.
LIMIT and RESERVE count bytes. Times are UTC milliseconds since the Unix epoch.
Use a private 32-byte key file. CHECK is the absolute path of a trusted checker.
Only claim and restore write WORK. Neither command creates a voter.
)";

struct Usage {};

uint64_t Number(std::string_view text) {
  uint64_t value;
  const auto end = text.data() + text.size();
  const auto [last, ec] = std::from_chars(text.data(), end, value);
  if (ec != std::errc{} || last != end || !value) throw Usage{};
  return value;
}

std::string Hex(const Digest& digest) {
  constexpr std::string_view digits = "0123456789abcdef";
  std::string result;
  for (auto n : digest) {
    result.push_back(digits[n >> 4]);
    result.push_back(digits[n & 15]);
  }
  return result;
}

Digest ReadDigest(std::string_view text) {
  Digest result;
  if (text.size() != result.size() * 2) throw Usage{};
  for (auto& byte : result) {
    const auto end = text.data() + 2;
    const auto [last, ec] = std::from_chars(text.data(), end, byte, 16);
    if (ec != std::errc{} || last != end) throw Usage{};
    text.remove_prefix(2);
  }
  return result;
}

// The job name uses the archive alphabet. Keep application data and
// arbitrary strings out of the inventory listing and error stream.
void Show(const Receipt& receipt) {
  const auto& p = receipt.plan;
  const auto cut = std::get<raft::LogPosition>(p.cut);
  std::cout << p.source.job << " term " << cut.term << " index " << cut.index << " captured_ms " << p.captured_ms
            << " confirmed_ms " << receipt.confirmed_ms << " manifest " << Hex(p.manifest) << '\n';
}

struct Enrollment {
  Inventory inventory;
  std::string group;

  Receipt Find(const std::string& job) const {
    auto receipt = inventory.Find(job);
    if (!receipt || receipt->plan.source.group != group) throw std::runtime_error("No matching receipt");
    return std::move(*receipt);
  }

  Receipt Select(const std::string& job, std::string_view manifest) const {
    auto prior = Find(job);
    if (ReadDigest(manifest) != prior.plan.manifest) throw std::runtime_error("Manifest differs from the review");
    return prior;
  }
};

// Catch aliases as well as nested directories. Losing the queue must
// never remove the key, the recovery inventory or the only other copy.
// The operator keeps these paths stable and provisions separate volumes.
void Separate(std::initializer_list<std::filesystem::path> paths) {
  namespace fs = std::filesystem;
  for (auto first = paths.begin(); first != paths.end(); ++first) {
    auto current = fs::canonical(*first);
    for (;;) {
      for (auto other = paths.begin(); other != paths.end(); ++other) {
        if (first != other && fs::equivalent(current, *other)) {
          throw std::invalid_argument("Separate the archive, inventory, key, queue and recovery workspace");
        }
      }
      if (current == current.root_path()) break;
      current = current.parent_path();
    }
  }
}

void PreviewJobs(const Enrollment& scope, Args args) {
  Retention policy{.as_of_ms = Number(args.front())};
  for (std::string_view flag : args.subspan(1)) {
    if (flag.starts_with("hold:")) {
      policy.holds.emplace(flag.substr(5));
    } else if (flag.starts_with("restore:")) {
      policy.restoring.emplace(flag.substr(8));
    } else {
      throw Usage{};
    }
  }

  const auto review = PreviewExpiry(scope.inventory, scope.group, policy);
  std::cout << "review " << Hex(review.review) << '\n';
  for (const auto& row : review.entries) {
    std::cout << (row.Candidate() ? "candidate " : "keep ");
    Show(row.receipt);
  }
}

// A cancellation can cross the last create. The next publish command
// must resolve that case by key. Transfer forbids a second create.
void Publish(const Enrollment& scope, Args args, bool cancel, Deadline deadline) {
  const Source source{scope.inventory.instance, args[0], scope.group, args[2], Number(args[3])};
  const std::filesystem::path spool(args[1]);
  const auto captured = Number(args[4]);
  const Budget budget{Number(args[5]), Number(args[6])};
  Separate({scope.inventory.path, spool, args[7], args[9]});

  auto destination = Directory(args[7]);
  const RecoveryKey key(args[8], args[9]);
  const auto protection = key.Borrow();
  const auto application = cancel ? CheckApplication{} : CheckWith(args[10], deadline);
  const auto plan = Prepare(spool, source, budget, captured, protection, deadline, application);
  Target target{scope.inventory.destination, *destination, budget};

  if (cancel) {
    Transfer transfer(spool, plan, protection, target, deadline);
    transfer.Cancel();
    if (transfer.Next() == Transfer::Phase::kCanceled) {
      std::cout << "canceled\n";
      return;
    }
    throw std::runtime_error("Manifest creation started. Reconcile publication with the same publish command");
  }

  Upload(spool, plan, protection, std::move(target), deadline);
  Show(scope.inventory.Confirm(plan, protection, *destination, deadline, application));
}

void VerifyJob(const Enrollment& scope, Args args, Deadline deadline) {
  const auto receipt = scope.Select(args[0], args[1]);
  Separate({scope.inventory.path, args[2], args[4]});
  auto site = Directory(args[2]);
  const RecoveryKey key(args[3], args[4]);
  const auto image = Verify(receipt.plan, key.Borrow(), *site, deadline);
  CheckWith(args[5], deadline)(image.view);
  Show(receipt);
}

// Review the digest before committing the independent authorization.
// Recompute it from the exact receipt and canonical workspace on claim.
void Decide(const Enrollment& scope, Args args, bool claim) {
  const auto receipt = scope.Select(args[0], args[1]);
  const std::filesystem::path root(args[2]);
  Separate({scope.inventory.path, root});
  const recovery::Approval approval{receipt,  args[3],  args[4], {args[5], args[6], args[7]}, args[8], Number(args[9]),
                                    args[10], args[11], args[12]};
  const auto ticket = approval.Issue(root);
  if (!claim) {
    std::cout << Hex(ticket.decision) << '\n';
    return;
  }

  if (ReadDigest(args[13]) != ticket.decision) throw std::runtime_error("Recovery decision changed");
  const Budget budget{Number(args[14]), Number(args[15])};
  auto owner = recovery::Claim::Create(root, approval, budget);
  owner.Check();
  if (owner.Authority().decision != ticket.decision) throw std::runtime_error("Workspace moved during claim");
  std::cout << "claimed " << Hex(ticket.decision) << '\n';
}

void Restore(Args args, Deadline deadline) {
  const recovery::Ticket ticket{args[1], Number(args[2]), ReadDigest(args[3])};
  const Budget budget{Number(args[4]), Number(args[5])};
  Separate({args[0], args[6], args[8]});

  const auto claim = recovery::Claim::Resume(args[0], ticket);
  auto site = Directory(args[6]);
  const RecoveryKey key(args[7], args[8]);
  claim.Download(key.Borrow(), *site, budget, deadline, CheckWith(args[9], deadline));
  Show(claim.Decision().source);
}

void Run(std::string_view action, Args args) {
  // This deadline covers one worker invocation. It cannot preempt a
  // blocked file system call. No part of this wait runs on the voter.
  const Deadline deadline{Deadline::Clock::now() + std::chrono::minutes(5)};
  if (action == "restore" && args.size() == 10) return Restore(args, deadline);
  if (args.size() < 4) throw Usage{};
  const Enrollment scope{{args[0], args[1], args[2]}, args[3]};
  args = args.subspan(4);

  if (action == "list" && args.empty()) {
    for (const auto& receipt : scope.inventory.List(scope.group)) Show(receipt);
  } else if (action == "status" && args.size() == 1) {
    Show(scope.Find(args[0]));
  } else if (action == "preview" && !args.empty()) {
    PreviewJobs(scope, args);
  } else if (action == "publish" && args.size() == 11) {
    Publish(scope, args, false, deadline);
  } else if (action == "cancel" && args.size() == 10) {
    Publish(scope, args, true, deadline);
  } else if (action == "verify" && args.size() == 6) {
    VerifyJob(scope, args, deadline);
  } else if (action == "plan" && args.size() == 13) {
    Decide(scope, args, false);
  } else if (action == "claim" && args.size() == 16) {
    Decide(scope, args, true);
  } else {
    throw Usage{};
  }
}

}  // namespace
}  // namespace quorumkit::backup::worker

int main(int argc, char** argv) {
  namespace worker = quorumkit::backup::worker;
  if (argc == 2 && std::string_view(argv[1]) == "--help") {
    std::cout << worker::kUsage;
    return 0;
  }
  try {
    if (argc < 2) throw worker::Usage{};
    if (std::signal(SIGPIPE, SIG_IGN) == SIG_ERR) throw std::runtime_error("Cannot handle checker exit");
    worker::Run(argv[1], {argv + 2, static_cast<size_t>(argc - 2)});
    return std::cout.flush() ? 0 : 1;
  } catch (const worker::Usage&) {
    std::cerr << worker::kUsage;
    return 2;
  } catch (const quorumkit::backup::InsufficientSpace& full) {
    std::cerr << "Need " << full.required << " bytes, have " << full.available << '\n';
  } catch (const std::exception& error) {
    std::cerr << "Archive operation stopped: " << error.what() << '\n';
  }
  return 1;
}
