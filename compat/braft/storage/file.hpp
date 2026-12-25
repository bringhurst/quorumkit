#pragma once

#include "../../../api/cpp/src/storage/file.hpp"

namespace quorumkit::braft::detail {

using storage::Corruption;
using storage::File;
using storage::ReadAt;
using storage::SyncDirectory;
using storage::SyncFile;
using storage::SysError;
using storage::WriteAll;
using storage::WriteAt;

}  // namespace quorumkit::braft::detail
