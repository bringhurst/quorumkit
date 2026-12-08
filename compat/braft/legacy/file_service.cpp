#include <braft/file_service.h>
#include <brpc/closure_guard.h>
#include <brpc/controller.h>
#include <gflags/gflags.h>

#include <algorithm>
#include <cerrno>
#include <limits>
#include <mutex>
#include <random>
#include <utility>

#include "../network_bytes.hpp"

namespace braft {

DEFINE_bool(raft_file_check_hole, false, "Omit zero-filled blocks from braft file replies");

namespace {

using quorumkit::braft::detail::WriteNetworkOrder;

bool AppendPiece(butil::IOBuf& out, uint64_t offset, const butil::IOBuf& bytes) {
  if (bytes.empty()) {
    return true;
  }

  if (bytes.size() > std::numeric_limits<uint32_t>::max()) {
    return false;
  }

  char header[sizeof(uint64_t) + sizeof(uint32_t)];
  WriteNetworkOrder(offset, header);
  WriteNetworkOrder(static_cast<uint32_t>(bytes.size()), header + sizeof(offset));
  if (out.append(header, sizeof(header)) != 0) {
    return false;
  }

  out.append(bytes);
  return true;
}

bool EncodeAttachment(butil::IOBuf& out, uint64_t offset, butil::IOBuf bytes) {
  if (!FLAGS_raft_file_check_hole) {
    return AppendPiece(out, offset, bytes);
  }

  while (!bytes.empty()) {
    const auto block = bytes.backing_block(0);
    const auto length = block.size();
    if (std::all_of(block.begin(), block.end(), [](char byte) { return byte == 0; })) {
      bytes.pop_front(length);
    } else {
      butil::IOBuf piece;
      bytes.cutn(&piece, length);
      if (!AppendPiece(out, offset, piece)) {
        return false;
      }
    }

    offset += length;
  }

  return true;
}

}  // namespace

FileServiceImpl::FileServiceImpl() : _next_id(0) {}

int FileServiceImpl::add_reader(FileReader* reader, int64_t* reader_id) {
  if (!reader || !reader_id) {
    errno = EINVAL;
    return -1;
  }

  std::random_device entropy;
  std::uniform_int_distribution<int64_t> ids(1, std::numeric_limits<int64_t>::max());
  std::scoped_lock lock(_mutex);
  do {
    _next_id = ids(entropy);
  } while (_reader_map.contains(_next_id));

  _reader_map.emplace(_next_id, reader);
  *reader_id = _next_id;
  return 0;
}

int FileServiceImpl::remove_reader(int64_t reader_id) {
  Map::node_type removed;
  {
    std::scoped_lock lock(_mutex);
    removed = _reader_map.extract(reader_id);
  }

  return removed ? 0 : -1;
}

void FileServiceImpl::get_file(google::protobuf::RpcController* controller, const GetFileRequest* request,
                               GetFileResponse* response, google::protobuf::Closure* done) {
  brpc::ClosureGuard complete(done);
  auto& call = *static_cast<brpc::Controller*>(controller);
  const auto offset = request->offset();
  const auto count = request->count();
  if (!request->IsInitialized() || offset < 0 || count <= 0 ||
      std::cmp_greater(offset, std::numeric_limits<off_t>::max()) ||
      std::cmp_greater(count, std::numeric_limits<size_t>::max()) || count > INT64_MAX - offset) {
    call.SetFailed(brpc::EREQUEST, "Invalid braft file request");
    return;
  }

  scoped_refptr<FileReader> reader;
  {
    std::scoped_lock lock(_mutex);
    const auto found = _reader_map.find(request->reader_id());
    if (found != _reader_map.end()) {
      reader = found->second;
    }
  }

  if (!reader) {
    call.SetFailed(ENOENT, "Snapshot reader is closed");
    return;
  }

  butil::IOBuf data;
  size_t read_size = 0;
  bool eof = false;
  const int error = reader->read_file(&data, request->filename(), static_cast<off_t>(offset),
                                      static_cast<size_t>(count), request->read_partly(), &read_size, &eof);
  if (error) {
    call.SetFailed(error, "Cannot read snapshot file");
    return;
  }

  butil::IOBuf attachment;
  if (data.size() > read_size || std::cmp_greater(read_size, INT64_MAX - offset) ||
      !EncodeAttachment(attachment, static_cast<uint64_t>(offset), std::move(data))) {
    call.SetFailed(EIO, "Invalid braft file reply");
    return;
  }

  response->set_eof(eof);
  response->set_read_size(static_cast<int64_t>(read_size));
  call.response_attachment().swap(attachment);
}

}  // namespace braft
