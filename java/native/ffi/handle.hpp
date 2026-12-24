#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace quorumkit::java {

// A handle owns the last reply. Java copies it before another downcall.
// Each bridge decodes its own operation numbers and request fields.
struct Handle {
  virtual ~Handle() = default;
  virtual const std::string& Call(int op, uint64_t argument, std::string_view request) = 0;
  std::string error;
};

}  // namespace quorumkit::java
