#pragma once

#include "quorumkit/abd/register.hpp"

namespace quorumkit::abd {

struct Cell {
  Tag tag{};
  std::string value;
};

// Reserve the operation number and writer counter in the same image as
// the local copy. No packet from the step can escape before publication.
struct Disk {
  uint64_t generation = 0;
  uint64_t sequence = 0;
  uint64_t reserved = 0;
  Cell cell;
};

enum class Kind : uint8_t { kQuery = 1, kReport, kCopy, kAck };

struct Message {
  Kind kind;
  Request request;
  Cell cell = {};  // An acknowledgment names the requested tag only.
  Tag saved = {};
};

Image Encode(const Options& options, const Disk& disk);
Disk Recover(const Options& options, const Image& image);
std::string Encode(const Options& options, const Message& message);
std::optional<Message> Decode(const Options& options, Peer from, std::string_view bytes);

}  // namespace quorumkit::abd
