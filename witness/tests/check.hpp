// Keep test checks active in release builds.
#pragma once

#include <cstdlib>
#include <iostream>
#include <string_view>

namespace witness::test {

// Print the failed prediction and stop the test.
inline void Check(bool ok, std::string_view prediction) {
  if (!ok) {
    std::cerr << prediction << '\n';
    std::exit(EXIT_FAILURE);
  }
}

}  // namespace witness::test
