#ifndef QUORUMKIT_TEST_BPCON_VECTOR_H
#define QUORUMKIT_TEST_BPCON_VECTOR_H

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

// Read both files from fixture.go. The Registry gives Alice the roster
// before the drawing. A desk gives her a copy of the votes later.
static uint8_t kRoster[4][1984];
static uint8_t kVotes[10440];

static void read_vector(const char* path, void* bytes, size_t size) {
  FILE* fixture = fopen(path, "rb");
  assert(fixture);
  assert(fread(bytes, 1, size, fixture) == size);
  assert(fgetc(fixture) == EOF && !ferror(fixture));
  assert(fclose(fixture) == 0);
}

static void read_book(void) {
  read_vector(CAPTION_DIR "/caption.keys", kRoster, sizeof(kRoster));
  read_vector(CAPTION_DIR "/caption.votes", kVotes, sizeof(kVotes));
}

#endif
