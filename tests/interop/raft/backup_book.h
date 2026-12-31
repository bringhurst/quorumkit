// Save the original result with each request. A retry after restore
// must find the same fee before returning that result.
#ifndef QUORUMKIT_TEST_BACKUP_BOOK_H
#define QUORUMKIT_TEST_BACKUP_BOOK_H

#include <assert.h>
#include <stdint.h>
#include <stdio.h>

typedef struct {
  uint8_t bytes[10];
} Book;

static int Charge(Book* book, uint8_t id, uint8_t amount) {
  uint8_t* bytes = book->bytes;
  const int end = 1 + 3 * bytes[0];
  for (int i = 1; i < end; i += 3) {
    if (bytes[i] == id) return bytes[i + 1] == amount ? bytes[i + 2] : -1;
  }

  assert(bytes[0] < 3);
  bytes[end] = id;
  bytes[end + 1] = amount;
  bytes[end + 2] = (end == 1 ? 0 : bytes[end - 1]) + amount;
  ++bytes[0];
  return bytes[end + 2];
}

static int ReadBook(void) {
  Book book = {{0}};
  assert(fread(book.bytes, 1, sizeof(book.bytes), stdin) == 7 && feof(stdin));
  assert(book.bytes[0] == 2);
  const int first = Charge(&book, 41, 7);
  const int conflict = Charge(&book, 41, 1);
  const int total = Charge(&book, 43, 1);
  printf("%d %d %d\n", first, conflict, total);
  return 0;
}

#endif
