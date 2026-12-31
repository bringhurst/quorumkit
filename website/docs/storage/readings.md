---
sidebar_label: Compare two readings
description: Find the first record where two offices disagree using the offline checker or any of the five SDKs.
---

# Did both offices see the same correction?

Two readers of a committed log must see the same bytes at every offset
both have read. A short reading can still be out of date.

Alice runs the north office of the National Goose Registry. She corrects
file 1042 from Dave to Steve. Dave inspected the goose. Bob calls from
the south office to ask why his screen shows Shirley, the goose on file
1043. Can a delay explain what Bob saw?

Log 7 holds the successive names on file 1042. Each record holds one
name in UTF-8. Offset 0 is the first name. Reader 10 at the north office
reports Dave and Steve. Reader 20 at the south office sends Bob two
reports, one before his screen changed and one after.

## Save the readings

Start at the checkout root on Linux or macOS with [Elan](https://github.com/leanprover/elan),
CMake 3.24 or newer, a C11 compiler and a C++20 compiler. Install the
SDK in a temporary directory. Keep the same shell for the rest of the page.

```sh
work=$(mktemp -d)
sdk="$work/sdk"
cmake -S . -B "$work/native" -DBUILD_TESTING=OFF -DCMAKE_INSTALL_LIBDIR=lib
cmake --build "$work/native" --parallel 4
cmake --install "$work/native" --prefix "$sdk"
```

The checker takes two lines. Start each with the log ID, reader ID and
first offset in unsigned decimal. Put the reader's earlier records before
`|` and the records from that offset onward after it. Write one hex word
per record, two digits per byte. Use `-` for a record with no bytes. It
still takes one offset. Dave is `44617665`.

```sh
north='7 10 0 | 44617665 5374657665'
printf '%s\n' "$north" '7 20 0 | 44617665' > "$work/early"
printf '%s\n' "$north" '7 20 0 | 44617665 536869726c6579' > "$work/late"
```

The files are enough to run the check. Both offices can go offline.

```sh
check="$sdk/bin/quorumkit-check-log"
"$check" < "$work/early"
"$check" < "$work/late" || test "$?" = 1
```

The first run prints `agree on [0,1)`. Only offset 0 appears in both
readings. The next run prints `conflict at offset 1: reader 10 = 5374657665, reader 20 = 536869726c6579`.
The second name differs. Delay alone cannot explain Shirley.

## Restore a prefix

Bob's office moves the first record to an archive. Try the late reading
again with just the live record. Then give the checker Bob's archived copy.

```sh
printf '%s\n' "$north" '7 20 1 | 536869726c6579' > "$work/gap"
printf '%s\n' "$north" '7 20 1 44617665 | 536869726c6579' > "$work/restored"
"$check" < "$work/gap" || test "$?" = 2
"$check" < "$work/restored" || test "$?" = 1
```

`incomplete: reader 20 needs [0,1)` asks for Bob's first record. Giving
it Alice's record could hide an earlier conflict. With Bob's archived
copy the checker finds the same conflict at offset 1.

| Exit status | Meaning |
| --- | --- |
| 0 | Both readers agree through the end of the shorter reading. |
| 1 | The checker found the first pair of different records. |
| 2 | The prior records must cover exactly `[0, first offset)` for each reader. |
| 3 | The checker could not run. Check standard error for malformed input, different logs or a runtime error. |

## Did the old office still take a write?

Use the same SDK to [check a numbered recording](evidence.md#which-line-is-missing).
The directory moves file 1042 from group 7 to group 9. Group 7 last
served generation 2 in term 90. Group 9 starts generation 3 in term 1.
The directory calls this move 8.

```sh
history_check="$sdk/bin/quorumkit-check-history"
printf '%s\n' '1 owners' '2 grant 1042 7 2 90' \
  '3 retire 8 1042 7 2 90 9 3 1' '4 publish 8 1042 7 2 90 9 3 1' \
  '5 activate 8 1042 7 2 90 9 3 1' > "$work/move"
printf '%s\n' '6 accept 1042 9 3 1' '7 end' > "$work/new"
printf '%s\n' '6 accept 1042 7 2 90' '7 end' > "$work/old"
cat "$work/move" "$work/new" | "$history_check"
cat "$work/move" "$work/old" | "$history_check" || test "$?" = 1
"$history_check" < "$work/move" || test "$?" = 2
```

The new office gets `ok`. The old office gets `event 6: write without authority`.
The last run stops at `incomplete: missing event 6`. An `end` marker
closes a recording only after the recorder has drained. Keep the
original numbers when a row goes missing.

The command returns 0 for agreement, 1 for a conflict, 2 for a gap
and 3 for malformed input or a runtime failure. The same reader takes
a numbered append recording starting with `open`. C callers pass the
whole UTF-8 buffer to `quorumkit_check_history`. C++ callers use
`quorumkit::history::CheckHistory`. The [native check][native-history]
uses the full byte count, including any embedded zero.

[native-history]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/Native.lean

## Compare the bytes in a program

Pick one language. The programs below use the same four pairs in order.
Each passes the record bytes directly. Only the command needs hex.

### C

`quorumkit_check_log` borrows the arrays and their bytes for the call.
The status tells you whether the output counts matching records, names a
conflicting offset or gives the required prefix length.

```c
// Did both offices see the same correction on file 1042?
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

#include "quorumkit/history.h"

static void compare(quorumkit_log_reading north, quorumkit_log_reading south) {
  uint64_t offset;
  switch (quorumkit_check_log(&north, &south, &offset)) {
    case QUORUMKIT_LOG_AGREE:
      printf("Matching records: %" PRIu64 "\n", offset);
      break;
    case QUORUMKIT_LOG_CONFLICT:
      printf("Conflict at offset %" PRIu64 "\n", offset);
      break;
    case QUORUMKIT_LOG_NEED_LEFT:
    case QUORUMKIT_LOG_NEED_RIGHT:
      printf("Missing records: %" PRIu64 "\n", offset);
      break;
    default:
      fputs("Could not compare the readings\n", stderr);
      exit(EXIT_FAILURE);
  }
}

int main(void) {
  const quorumkit_log_record alice[] = {{(const uint8_t*)"Dave", 4}, {(const uint8_t*)"Steve", 5}};
  const quorumkit_log_record bob[] = {{(const uint8_t*)"Dave", 4}, {(const uint8_t*)"Shirley", 7}};
  const quorumkit_log_reading north = {.log = 7, .reader = 10, .records = {alice, 2}};
  quorumkit_log_reading south = {.log = 7, .reader = 20, .records = {bob, 1}};
  compare(north, south);

  south.records.count = 2;
  compare(north, south);

  // Bob's first record now lives in the archive.
  south.base = 1;
  south.records = (quorumkit_log_records){bob + 1, 1};
  compare(north, south);

  south.prior = (quorumkit_log_records){bob, 1};
  compare(north, south);
}
```

Build `readings.c` with `QuorumKit::HistoryC`:

```sh
cp -R api/c/examples/history "$work/c"
cmake -S "$work/c" -B "$work/c-build" -DCMAKE_PREFIX_PATH="$sdk"
cmake --build "$work/c-build" --target readings_c
"$work/c-build/readings_c"
```

### C++

Keep both spans alive through `CheckLog`. A `Conflict` owns both reader
IDs and copies of the two records. You can release the input buffers.

```cpp
// Did both offices see the same correction on file 1042?
#include <array>
#include <iostream>
#include <string>

#include "quorumkit/history.hpp"

using namespace quorumkit::history;

int main() {
  const std::array<std::string, 2> alice{"Dave", "Steve"};
  const std::array<std::string, 2> bob{"Dave", "Shirley"};
  const Reading north{7, 10, alice};

  const auto compare = [&](Reading south) {
    const auto result = CheckLog(north, south);
    if (const auto* match = std::get_if<Agreement>(&result)) {
      std::cout << "Matching records: " << match->length << '\n';
    } else if (const auto* conflict = std::get_if<Conflict>(&result)) {
      std::cout << "Conflict at offset " << conflict->offset << '\n';
    } else {
      std::cout << "Missing records: " << std::get<MissingPrefix>(result).length << '\n';
    }
  };

  const auto records = std::span(bob);
  compare({7, 20, records.first(1)});
  compare({7, 20, records});

  // Bob's first record now lives in the archive.
  compare({7, 20, records.last(1), 1});
  compare({7, 20, records.last(1), 1, records.first(1)});
}
```

Build `readings.cpp` with `QuorumKit::History`:

```sh
cp -R api/cpp/examples/history "$work/cpp"
cmake -S "$work/cpp" -B "$work/cpp-build" -DCMAKE_PREFIX_PATH="$sdk"
cmake --build "$work/cpp-build" --target readings_cpp
"$work/cpp-build/readings_cpp"
```

### Java

Use JDK 25. Save this as `Readings.java` in the checkout root.
`LogReading` copies the input arrays. `Evidence.bytes()` gives the
caller a fresh copy each time.

```java
import static java.nio.charset.StandardCharsets.UTF_8;

import java.util.List;
import org.quorumkit.history.LogReading;

class Readings {
  static void compare(LogReading north, LogReading south) {
    String result = switch (north.checkAgainst(south)) {
      case LogReading.Agreement a -> "Matching records: " + a.length();
      case LogReading.Conflict c -> "Conflict at offset " + c.offset();
      case LogReading.MissingPrefix m -> "Missing records: " + m.length();
    };
    System.out.println(result);
  }

  public static void main(String[] args) {
    var north = new LogReading(7, 10, List.of("Dave".getBytes(UTF_8), "Steve".getBytes(UTF_8)));
    var first = "Dave".getBytes(UTF_8);
    var second = "Shirley".getBytes(UTF_8);
    compare(north, new LogReading(7, 20, List.of(first)));
    compare(north, new LogReading(7, 20, List.of(first, second)));

    // Bob's first record now lives in the archive.
    compare(north, new LogReading(7, 20, List.of(second), 1, List.of()));
    compare(north, new LogReading(7, 20, List.of(second), 1, List.of(first)));
  }
}
```

```sh
(cd api/java && ./gradlew shadowJar)
cp api/java/build/libs/quorumkit-all.jar "$work/"
javac -cp "$work/quorumkit-all.jar" -d "$work" Readings.java
java --enable-native-access=ALL-UNNAMED -Djava.library.path="$sdk/lib" \
  -cp "$work:$work/quorumkit-all.jar" Readings
```

### Python

Use [uv](https://docs.astral.sh/uv/getting-started/installation/) and
Python 3.11 or newer. A `Reading` takes a tuple of byte strings. The
conflict holds references to the two immutable strings.

```python
"""Did both offices see the same correction on file 1042?"""

from quorumkit.history import Agreement, Conflict, Reading, check_log

north = Reading(7, 10, (b"Dave", b"Steve"))


def compare(south: Reading) -> None:
    result = check_log(north, south)
    if isinstance(result, Agreement):
        print(f"Matching records: {result.length}")
    elif isinstance(result, Conflict):
        print(f"Conflict at offset {result.offset}")
    else:
        print(f"Missing records: {result.length}")


compare(Reading(7, 20, (b"Dave",)))
compare(Reading(7, 20, (b"Dave", b"Shirley")))

# Bob's first record now lives in the archive.
compare(Reading(7, 20, (b"Shirley",), base=1))
compare(Reading(7, 20, (b"Shirley",), base=1, prior=(b"Dave",)))
```

```sh
uv venv --python '>=3.11' "$work/python"
uv pip install --python "$work/python/bin/python" ./api/python
suffix=so
if [ "$(uname)" = Darwin ]; then
  suffix=dylib
fi
export QUORUMKIT_NATIVE="$sdk/lib/libquorumkit_native.$suffix"
cp api/python/examples/readings.py "$work/"
"$work/python/bin/python" -I "$work/readings.py"
```

### Rust

Use Rust 1.85 or newer. The two readings and any conflict borrow the
original byte slices. Keep them alive until you finish with the result.

```rust
//! Did both offices see the same correction on file 1042?
use quorumkit::history::{Error, Reading, Verdict, check_log};

fn main() -> Result<(), Error> {
    let north = Reading::new(7, 10, &[b"Dave", b"Steve"]);
    let compare = |south: Reading<'_>| -> Result<(), Error> {
        match check_log(north, south)? {
            Verdict::Agreement { length } => println!("Matching records: {length}"),
            Verdict::Conflict { offset, .. } => println!("Conflict at offset {offset}"),
            Verdict::MissingPrefix { length, .. } => println!("Missing records: {length}"),
        }
        Ok(())
    };

    compare(Reading::new(7, 20, &[b"Dave"]))?;
    compare(Reading::new(7, 20, &[b"Dave", b"Shirley"]))?;

    // Bob's first record now lives in the archive.
    let mut south = Reading::new(7, 20, &[b"Shirley"]);
    south.base = 1;
    compare(south)?;

    south.prior = &[b"Dave"];
    compare(south)
}
```

```sh
export LIBRARY_PATH="$sdk/lib"
case "$(uname)" in
  Darwin) export DYLD_LIBRARY_PATH="$sdk/lib" ;;
  Linux) export LD_LIBRARY_PATH="$sdk/lib" ;;
esac
cargo new --vcs none "$work/reader"
cargo add --manifest-path "$work/reader/Cargo.toml" --path api/rust
cp api/rust/examples/readings.rs "$work/reader/src/main.rs"
cargo run --manifest-path "$work/reader/Cargo.toml"
```

## What can Bob conclude?

All five programs print:

```text
Matching records: 1
Conflict at offset 1
Missing records: 1
Conflict at offset 1
```

Bob can show Alice the first position where their offices disagree.
The [comparison rule][rule] and [proof][proof] cover [prefix agreement][contract]
for two decoded readings. The host must authenticate each reading, keep
record boundaries and include only committed bytes from the same log.
A current answer needs its own read barrier.

Try changing the south office's second name to Steve. The second and
fourth lines should each report two matching records. The third line
still asks for Bob's first record.

The checker and all five programs exit after printing the results. The
four input files stay in `$work` for another run. Remove that directory
and your copy of `Readings.java` when you finish.

[rule]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Native.lean
[proof]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/HistoryChecks/Proofs/Native.lean
[contract]: https://github.com/bringhurst/quorumkit/blob/master/lean/QuorumKit/Specification/ReplicatedLog.lean
