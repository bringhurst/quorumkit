#include "handle.hpp"

#include <exception>

using quorumkit::java::Handle;

extern "C" {

[[gnu::visibility("default")]] void qk_java_close(Handle* handle) noexcept { delete handle; }

// A negative length reports a fatal error. Java closes the handle before
// accepting more work. If even copying the message fails, return zero.
[[gnu::visibility("default")]] int64_t qk_java_call(Handle* handle, int op, uint64_t argument, const char* data,
                                                    int64_t size, const char** output) noexcept {
  try {
    const auto& result = handle->Call(op, argument, std::string_view(data, size));
    *output = result.data();
    return static_cast<int64_t>(result.size());
  } catch (const std::exception& e) {
    try {
      handle->error = e.what();
      *output = handle->error.data();
      return -static_cast<int64_t>(handle->error.size());
    } catch (...) {
      return 0;
    }
  } catch (...) {
    return 0;
  }
}
}
