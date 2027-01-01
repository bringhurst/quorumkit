// Does a voter send the same bytes for a number at any offset?
#include "record_io.hpp"

#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

int main() {
  using namespace std::string_view_literals;
  quorumkit::bytes::Writer out;

  // Start one byte into the packet. Check the bytes directly so a
  // matching mistake in the reader cannot hide a change of format.
  out.Byte(0x42);
  out.Count(0x01234567);
  out.Long(0x89abcdef00112233);
  out.Bytes("a\0b"sv);
  constexpr auto expected =
      "\x42\x01\x23\x45\x67\x89\xab\xcd\xef\x00\x11\x22\x33"
      "\x00\x00\x00\x03"
      "a\0b"sv;
  assert(out.data == expected);

  // Java reads a count as a signed integer. Refuse the first value
  // outside that range before adding anything to the record.
  out.Count(INT32_MAX);
  out.Long(UINT64_MAX);
  const auto saved = out.data;
  assert(saved.ends_with("\x7f\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff"sv));

  try {
    out.Count(uint64_t{1} << 31);
    assert(false);
  } catch (const std::length_error&) {
    assert(out.data == saved);
  }
}
