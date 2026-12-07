#include <braft/route_table.h>
#include <gflags/gflags.h>

#include <cerrno>
#include <memory>
#include <mutex>
#include <unordered_map>

#include "cli.hpp"
#include "peer_id.hpp"

namespace braft::rtb {

DEFINE_int32(initial_route_table_cap, 128, "Initial capacity of the Raft route table");

namespace {

namespace legacy = quorumkit::braft::legacy;

struct Route {
  std::shared_ptr<const Configuration> voters;
  PeerId leader;
};

struct Routes {
  Routes() {
    if (FLAGS_initial_route_table_cap > 0) {
      groups.reserve(static_cast<std::size_t>(FLAGS_initial_route_table_cap));
    }
  }

  std::mutex mutex;
  std::unordered_map<GroupId, Route> groups;
};

Routes& Table() {
  static Routes table;
  return table;
}

}  // namespace

int update_configuration(const GroupId& group, const Configuration& voters) {
  if (voters.empty()) {
    return -1;
  }

  auto copy = std::make_shared<const Configuration>(voters);
  auto& table = Table();
  std::scoped_lock lock(table.mutex);
  auto& route = table.groups[group];
  route.voters = std::move(copy);
  if (!voters.contains(route.leader)) {
    route.leader.reset();
  }

  return 0;
}

int update_configuration(const GroupId& group, const std::string& text) {
  Configuration voters;
  return voters.parse_from(text) == 0 ? update_configuration(group, voters) : -1;
}

int select_leader(const GroupId& group, PeerId* leader) {
  if (!leader) {
    return -1;
  }

  auto& table = Table();
  std::scoped_lock lock(table.mutex);
  const auto found = table.groups.find(group);
  if (found == table.groups.end()) {
    return -1;
  }

  if (found->second.leader.is_empty()) {
    return 1;
  }

  *leader = found->second.leader;
  return 0;
}

int update_leader(const GroupId& group, const PeerId& leader) {
  auto& table = Table();
  std::scoped_lock lock(table.mutex);
  if (const auto found = table.groups.find(group); found != table.groups.end()) {
    found->second.leader = leader;
  }

  return 0;
}

int update_leader(const GroupId& group, const std::string& text) {
  if (text.empty()) {
    return update_leader(group, PeerId{});
  }

  const auto leader = legacy::DecodePeerId(text, true);
  return leader ? update_leader(group, *leader) : -1;
}

butil::Status refresh_leader(const GroupId& group, int timeout_ms) {
  auto& table = Table();
  std::shared_ptr<const Configuration> voters;
  {
    std::scoped_lock lock(table.mutex);
    const auto found = table.groups.find(group);
    if (found == table.groups.end()) {
      return {ENOENT, "Group %s is not in the route table", group.c_str()};
    }

    voters = found->second.voters;
  }

  cli::CliOptions options;
  options.timeout_ms = timeout_ms;
  legacy::Leader leader;
  if (auto status = legacy::FindLeader(group, *voters, options, leader); !status.ok()) {
    return status;
  }

  std::scoped_lock lock(table.mutex);
  const auto found = table.groups.find(group);
  if (found == table.groups.end() || found->second.voters != voters) {
    return {EAGAIN, "Group %s changed during leader lookup", group.c_str()};
  }

  found->second.leader = leader.peer;
  return {};
}

int remove_group(const GroupId& group) {
  auto& table = Table();
  std::scoped_lock lock(table.mutex);
  return table.groups.erase(group) == 1 ? 0 : -1;
}

}  // namespace braft::rtb
