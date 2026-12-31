// Only Pin touches the voter. The reservation and the detached copy
// can run on a worker with no driver or application callback in scope.
#include "export.hpp"

#ifdef QUORUMKIT_RAFT_BACKUP
#include <cstring>

#include "../../backup/queue.hpp"
#endif

using ExportResult = quorumkit_raft_export_result;

#ifdef QUORUMKIT_RAFT_BACKUP
namespace backup = quorumkit::backup;

struct quorumkit_raft_export {
  backup::Copy copy;
};

namespace {

bool Field(const char* value, size_t limit) { return value && *value && strnlen(value, limit + 1) <= limit; }

// A full or busy queue does not affect the running voter. Keep these
// errors separate from damage found while checking its published image.
template <class Action>
ExportResult Worker(Action action) {
  try {
    action();
    return QUORUMKIT_RAFT_EXPORT_OK;
  } catch (const std::invalid_argument&) {
    return QUORUMKIT_RAFT_EXPORT_INVALID;
  } catch (const std::system_error& error) {
    if (error.code() == std::errc::file_exists) return QUORUMKIT_RAFT_EXPORT_EXISTS;
    if (error.code() == std::errc::resource_unavailable_try_again) return QUORUMKIT_RAFT_EXPORT_BUSY;
    if (error.code() == std::errc::no_space_on_device) return QUORUMKIT_RAFT_EXPORT_FULL;
    return QUORUMKIT_RAFT_EXPORT_IO_ERROR;
  } catch (...) {
    return QUORUMKIT_RAFT_EXPORT_IO_ERROR;
  }
}

}  // namespace

ExportResult quorumkit_raft_export_reserve(const quorumkit_raft_export_options* options, quorumkit_raft_export** out) {
  if (!options || !out) return QUORUMKIT_RAFT_EXPORT_INVALID;
  const auto& [spool, instance, job, group, format, minimum, limit, reserve] = *options;
  if (!Field(spool, 4096) || !Field(instance, 128) || !Field(job, 128) || !Field(group, 256) || !Field(format, 256) ||
      minimum >= INT64_MAX) {
    return QUORUMKIT_RAFT_EXPORT_INVALID;
  }

  return Worker(
      [&] { *out = new quorumkit_raft_export{{spool, {instance, job, group, format, minimum}, {limit, reserve}}}; });
}

ExportResult quorumkit::raft::peer::Pin(Endpoint& voter, quorumkit_raft_export* job, quorumkit_raft_log_position* cut) {
  if (job->copy.Next() != backup::Copy::Phase::kReserved) return QUORUMKIT_RAFT_EXPORT_INVALID;
  try {
    if (!job->copy.Pin(voter)) return QUORUMKIT_RAFT_EXPORT_NOT_READY;
    const auto position = job->copy.Position();
    *cut = {position.term, position.index};
    return QUORUMKIT_RAFT_EXPORT_OK;
  } catch (const std::invalid_argument&) {
    return QUORUMKIT_RAFT_EXPORT_INVALID;
  } catch (const std::bad_alloc&) {
    // No driver step ran. A shortfall in the optional copy must not
    // prevent the voter from processing its next required write.
    return QUORUMKIT_RAFT_EXPORT_IO_ERROR;
  } catch (...) {
    return QUORUMKIT_RAFT_EXPORT_STOPPED;
  }
}

ExportResult quorumkit_raft_export_finish(quorumkit_raft_export* job) {
  if (!job || job->copy.Next() != backup::Copy::Phase::kPinned) return QUORUMKIT_RAFT_EXPORT_INVALID;
  return Worker([&] {
    job->copy.Step();  // Write and sync the detached image.
    job->copy.Step();  // Read it back before publishing ready.
  });
}

void quorumkit_raft_export_close(quorumkit_raft_export* job) { delete job; }

#else

ExportResult quorumkit_raft_export_reserve(const quorumkit_raft_export_options*, quorumkit_raft_export**) {
  return QUORUMKIT_RAFT_EXPORT_UNAVAILABLE;
}

ExportResult quorumkit::raft::peer::Pin(Endpoint&, quorumkit_raft_export*, quorumkit_raft_log_position*) {
  return QUORUMKIT_RAFT_EXPORT_UNAVAILABLE;
}

ExportResult quorumkit_raft_export_finish(quorumkit_raft_export*) { return QUORUMKIT_RAFT_EXPORT_UNAVAILABLE; }

void quorumkit_raft_export_close(quorumkit_raft_export*) {}

#endif
