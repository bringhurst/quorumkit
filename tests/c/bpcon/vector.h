#ifndef QUORUMKIT_TEST_BPCON_VECTOR_H
#define QUORUMKIT_TEST_BPCON_VECTOR_H

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

// Read both files from fixture.go. The shop gives Ada the roster
// before the drawing. A cashier gives her a copy of the votes later.
static uint8_t kRoster[4][1984];
static uint8_t kVotes[10440];

static void read_vector(const char* path, void* bytes, size_t size) {
  FILE* fixture = fopen(path, "rb");
  assert(fixture);
  assert(fread(bytes, 1, size, fixture) == size);
  assert(fgetc(fixture) == EOF && !ferror(fixture));
  assert(fclose(fixture) == 0);
}

static void read_moon(void) {
  read_vector(MOON_DIR "/moon.keys", kRoster, sizeof(kRoster));
  read_vector(MOON_DIR "/moon.votes", kVotes, sizeof(kVotes));
}

#endif
