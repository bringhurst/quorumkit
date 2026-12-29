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
