package org.quorumkit.paxos;

import static java.nio.charset.StandardCharsets.UTF_8;

import java.nio.file.Path;
import org.jspecify.annotations.NullMarked;

/// Pass the path to the same directory owner that C++ uses. The native replica holds the lock.
@NullMarked
record DirectoryJournal(Path path) implements Journal {
  DirectoryJournal(Path path) {
    this.path = path.toAbsolutePath();
    var name = this.path.toString();
    if (!UTF_8.newEncoder().canEncode(name) || !this.path.equals(Path.of(name))) {
      throw new IllegalArgumentException("Expected a local Paxos directory with a UTF-8 name");
    }
  }
}
