#include "quorumkit/bpcon/voter.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <vector>

#include "drawing.hpp"
#include "fields.hpp"
#include "quorumkit/bpcon.h"
#include "record_io.hpp"

namespace quorumkit::bpcon::java {
namespace {

// When can Java sign D's vote? Ask Lean for the new disk and text
// together. Return both to Java so it can finish the write first.
// See Lamport, Byzantizing Paxos by Refinement, sections 5 and 6.1.
enum Operation : uint8_t { kCreate, kStatus, kPrepare, kApprove, kCast, kPack };

std::string_view View(const uint8_t* bytes, size_t size) { return {reinterpret_cast<const char*>(bytes), size}; }

bool Ready(bytes::Writer& out, quorumkit_bpcon_action action) {
  switch (action) {
    case QUORUMKIT_BPCON_READY:
      out.Byte(0);
      return true;
    case QUORUMKIT_BPCON_INVALID_INPUT:
      out.Byte(1);
      break;
    case QUORUMKIT_BPCON_INVALID_IMAGE:
      out.Byte(2);
      break;
    case QUORUMKIT_BPCON_INVALID_EVIDENCE:
      out.Byte(3);
      break;
    case QUORUMKIT_BPCON_REFUSED:
      out.Byte(4);
      break;
    case QUORUMKIT_BPCON_VOTER_UNAVAILABLE:
      out.Byte(5);
      break;
  }
  return false;
}

size_t Count(bytes::Reader& in) {
  const auto count = in.Byte();
  if (count > QUORUMKIT_BPCON_MAX_VOTERS) {
    throw bytes::InvalidPacket();
  }
  return count;
}

// Each message ends in two signatures. Borrow the text directly
// from the request until the C call returns. Even a full report fits.
std::span<const uint8_t> Text(bytes::Reader& in, std::span<uint8_t, QUORUMKIT_BPCON_SIGNATURE_BYTES> signature,
                              size_t limit) {
  const auto size = in.Number(4);
  if (size <= signature.size() || size > limit + signature.size() || size > in.data.size()) {
    throw bytes::InvalidPacket();
  }

  const auto* start = reinterpret_cast<const uint8_t*>(in.data.data());
  const size_t length = size - signature.size();
  std::copy_n(start + length, signature.size(), signature.begin());
  in.data.remove_prefix(size);
  return {start, length};
}

void Receipt(bytes::Reader& in, bytes::Writer& out) {
  std::vector<Vote> votes(Count(in));
  for (auto& vote : votes) {
    const auto text = Text(in, vote.signature, QUORUMKIT_BPCON_MAX_VOTE_TEXT);
    vote.text.assign(text.begin(), text.end());
  }
  in.End();

  const auto receipt = Pack(votes);
  if (!receipt) {
    out.Byte(3);
    return;
  }

  out.Byte(0);
  out.data.append(View(receipt->data(), receipt->size()));
}

quorumkit_bpcon_action Stage(uint8_t op, bytes::Reader& in, quorumkit_bpcon_voter voter, quorumkit_bpcon_save* save) {
  const auto round = in.Number();
  if (op == kPrepare) {
    in.End();
    return quorumkit_bpcon_v2_prepare(voter, round, save);
  }

  const auto name = in.Bytes(QUORUMKIT_BPCON_MAX_VALUE);
  const quorumkit_bpcon_proposal proposal{round, reinterpret_cast<const uint8_t*>(name.data()), name.size()};
  if (op == kApprove) {
    const auto prior = in.Number();
    std::vector<quorumkit_bpcon_report> reports(Count(in));
    for (auto& report : reports) {
      const auto text = Text(in, report.signature, QUORUMKIT_BPCON_MAX_TEXT);
      report.text = text.data();
      report.size = text.size();
    }
    in.End();

    return quorumkit_bpcon_v2_approve(voter, proposal, prior, reports.data(), reports.size(), save);
  }
  if (op == kCast) {
    std::vector<quorumkit_bpcon_approval> approvals(Count(in));
    for (auto& approval : approvals) {
      approval.peer = Text(in, approval.signature, 1).front();
    }
    in.End();

    return quorumkit_bpcon_v2_cast(voter, proposal, approvals.data(), approvals.size(), save);
  }
  throw bytes::InvalidPacket();
}

void Act(bytes::Reader& in, bytes::Writer& out) {
  const auto op = in.Byte();
  if (op == kPack) {
    Receipt(in, out);
    return;
  }

  const auto drawing = ReadDrawing(in);
  const NativeDrawing native(drawing);
  const auto peer = in.Byte();
  quorumkit_bpcon_image image;
  if (op == kCreate) {
    in.End();
    if (Ready(out, quorumkit_bpcon_v2_create(&native.view, peer, &image))) {
      out.data.append(View(image.bytes, image.size));
    }
    return;
  }

  const auto saved = in.Bytes(sizeof(image.bytes));
  image.size = saved.size();
  std::memcpy(image.bytes, saved.data(), saved.size());
  const quorumkit_bpcon_voter voter{&native.view, peer, &image};
  if (op == kStatus) {
    in.End();
    quorumkit_bpcon_status status;
    if (Ready(out, quorumkit_bpcon_v2_reopen(voter, &status))) {
      out.Long(status.floor);
      out.Long(status.last_approval);
      out.Long(status.last_vote);
      out.Count(status.approval_count);
    }
    return;
  }

  quorumkit_bpcon_save save;
  if (Ready(out, Stage(op, in, voter, &save))) {
    out.Bytes(View(save.image.bytes, save.image.size));
    out.data.append(View(save.text, save.size));
  }
}

}  // namespace

extern "C" [[gnu::visibility("default")]] int32_t qk_java_bpcon_v2_voter(const char* input, int64_t size, char* output,
                                                                         int64_t capacity) noexcept {
  try {
    if (!input || size < 1 || !output || capacity < 1) {
      return 0;
    }

    bytes::Reader in{std::string_view(input, static_cast<size_t>(size))};
    bytes::Writer out;
    Act(in, out);
    return Copy(out, output, capacity);
  } catch (...) {
    return 0;
  }
}

}  // namespace quorumkit::bpcon::java
