// Can B use an old acknowledgment for its next write? Deliver the copy
// left by C++ to A. Save A's reply for the next host to try.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "quorumkit/abd/register.h"

// The parent owns A's lock. Leave room for the generation and one
// extra byte so a long record fails the end-of-file check.
static quorumkit_abd_bytes Read(const char* name, uint8_t* data) {
  FILE* file = fopen(name, "rb");
  assert(file);

  const size_t n = fread(data, 1, QUORUMKIT_ABD_MAX_RECORD + 9, file);
  assert(feof(file) && !ferror(file) && n > 0);
  assert(fclose(file) == 0);
  return (quorumkit_abd_bytes){data, n};
}

static void Write(const char* name, quorumkit_abd_bytes bytes) {
  FILE* file = fopen(name, "wb");
  assert(file);

  assert(fwrite(bytes.data, 1, bytes.size, file) == bytes.size);
  assert(fclose(file) == 0);
}

static void Publish(quorumkit_abd_image save) {
  FILE* next = fopen("first/next", "wb");
  assert(next);

  for (int shift = 56; shift >= 0; shift -= 8) {
    assert(fputc((uint8_t)(save.generation >> shift), next) != EOF);
  }

  assert(fwrite(save.bytes.data, 1, save.bytes.size, next) == save.bytes.size);
  assert(fclose(next) == 0);
  assert(rename("first/next", "first/image") == 0);
}

int main(int argc, char** argv) {
  const bool late = argc == 1;
  assert(late || (argc == 2 && strcmp(argv[1], "serve") == 0));

  const quorumkit_abd_options config = {.name = {(const uint8_t*)"doors", 5},
                                        .peer = 0,
                                        .size = 2,
                                        .writer = QUORUMKIT_ABD_ALL_WRITERS,
                                        .initial = {(const uint8_t*)"Gale", 4},
                                        .encoding = {(const uint8_t*)"bytes", 5}};

  uint8_t data[QUORUMKIT_ABD_MAX_RECORD + 9];
  const quorumkit_abd_bytes record = Read("first/image", data);
  assert(record.size > 8);

  uint64_t generation = 0;
  for (int i = 0; i < 8; ++i) {
    generation = generation * 256 + data[i];
  }

  quorumkit_abd_register* a = NULL;
  const quorumkit_abd_image saved = {generation, {data + 8, record.size - 8}};
  quorumkit_abd_image save;
  quorumkit_abd_step step;
  assert(quorumkit_abd_reopen(&config, &saved, &a, &save) == QUORUMKIT_ABD_OK);
  assert(!save.generation && quorumkit_abd_release(a, &step) == QUORUMKIT_ABD_OK);
  assert(!step.pending);
  if (late) {
    assert(step.local.counter == 2 && step.local.writer == 0);
  }

  const quorumkit_abd_bytes request = Read(late ? "late-copy" : "request", data);
  assert(quorumkit_abd_receive(a, 1, request, &save) == QUORUMKIT_ABD_OK);
  if (save.generation) {
    assert(save.generation == generation + 1);
    Publish(save);
  }

  assert(quorumkit_abd_release(a, &step) == QUORUMKIT_ABD_OK);
  assert(step.destinations == 2);
  if (late) {
    assert(save.generation && step.local.counter == 3 && step.local.writer == 1);
  }

  Write(late ? "old-ack" : "response", step.packet);
  quorumkit_abd_close(a);
}
