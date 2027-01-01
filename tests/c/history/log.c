// What can the Registry learn from two readings and no running voters?
#include <assert.h>
#include <stdint.h>
#include <string.h>

#include "quorumkit/history.h"

static void Prefix(void) {
  const uint8_t name[] = {0, 255, 42};
  const uint8_t changed[] = {0, 255, 43};
  const quorumkit_log_record a[] = {{NULL, 0}, {name, sizeof(name)}};
  const quorumkit_log_record b[] = {{NULL, 0}, {changed, sizeof(changed)}};
  const quorumkit_log_reading alice = {.log = 7, .reader = 1, .records = {a, 2}};
  quorumkit_log_reading bob = {.log = 7, .reader = 2, .records = {b, 1}};

  uint64_t offset = UINT64_MAX;
  assert(quorumkit_check_log(&alice, &bob, &offset) == QUORUMKIT_LOG_AGREE && offset == 1);
  assert(quorumkit_check_log(&bob, &alice, &offset) == QUORUMKIT_LOG_AGREE && offset == 1);
  assert(quorumkit_check_log(&alice, &alice, &offset) == QUORUMKIT_LOG_AGREE && offset == 2);

  bob.records.count = 2;
  assert(quorumkit_check_log(&alice, &bob, &offset) == QUORUMKIT_LOG_CONFLICT && offset == 1);

  // The prior record belongs to Bob's observation. Alice's copy cannot
  // establish what Bob saw before compaction.
  bob.base = 1;
  bob.records = (quorumkit_log_records){b + 1, 1};
  assert(quorumkit_check_log(&alice, &bob, &offset) == QUORUMKIT_LOG_NEED_RIGHT && offset == 1);
  assert(quorumkit_check_log(&bob, &alice, &offset) == QUORUMKIT_LOG_NEED_LEFT && offset == 1);
  assert(quorumkit_check_log(&bob, &bob, &offset) == QUORUMKIT_LOG_NEED_LEFT && offset == 1);

  bob.prior = (quorumkit_log_records){b, 1};
  assert(quorumkit_check_log(&alice, &bob, &offset) == QUORUMKIT_LOG_CONFLICT && offset == 1);
  bob.prior.data = b + 1;
  assert(quorumkit_check_log(&alice, &bob, &offset) == QUORUMKIT_LOG_CONFLICT && offset == 0);
  bob.base = UINT64_MAX;
  assert(quorumkit_check_log(&alice, &bob, &offset) == QUORUMKIT_LOG_NEED_RIGHT && offset == UINT64_MAX);
}

static void Boundaries(void) {
  const uint8_t text[] = {'a', 'b', 'c'};
  const quorumkit_log_record first[] = {{text, 1}, {text + 1, 2}};
  const quorumkit_log_record second[] = {{text, 2}, {text + 2, 1}};
  const quorumkit_log_reading a = {.records = {first, 2}};
  const quorumkit_log_reading b = {.records = {second, 2}};
  const quorumkit_log_reading empty = {0};

  uint64_t offset = 42;
  assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_CONFLICT && offset == 0);
  assert(quorumkit_check_log(&empty, &b, &offset) == QUORUMKIT_LOG_AGREE && offset == 0);
}

// Alice and Bob each bring a trusted prefix and a later reading. Move
// both cuts across an empty record and the end of the shorter reading.
static void Cuts(void) {
  const uint8_t fees[] = {7, 2, 1};
  const uint8_t other[] = {7, 2, 9};
  const quorumkit_log_record north[] = {{fees, 1}, {NULL, 0}, {fees + 1, 1}, {fees + 2, 1}};
  const quorumkit_log_record south[] = {{other, 1}, {NULL, 0}, {other + 1, 1}, {other + 2, 1}};

  for (size_t left = 0; left <= 4; ++left) {
    for (size_t right = 0; right <= 3; ++right) {
      quorumkit_log_reading a = {7, 10, left, {north, left}, {north + left, 4 - left}};
      quorumkit_log_reading b = {7, 20, right, {south, right}, {south + right, 3 - right}};
      uint64_t offset = UINT64_MAX;
      assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_AGREE && offset == 3);

      ++b.records.count;
      assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_CONFLICT && offset == 3);

      // A short prior leaves the whole question open, even when both
      // suffixes show the disagreement. Ask the left reader first.
      if (right) --b.prior.count;
      if (left) {
        --a.prior.count;
        assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_NEED_LEFT && offset == left);
        ++a.prior.count;
      }
      if (right) {
        assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_NEED_RIGHT && offset == right);
      }
    }
  }
}

static void Invalid(void) {
  const quorumkit_log_reading a = {.log = 7};
  quorumkit_log_reading b = {.log = 8};
  uint64_t offset = 43;
  assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_INVALID);
  assert(quorumkit_check_log(NULL, &a, &offset) == QUORUMKIT_LOG_INVALID);
  assert(quorumkit_check_log(&a, &a, NULL) == QUORUMKIT_LOG_INVALID);

  b.log = 7;
  b.records.count = 1;
  assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_INVALID);
  quorumkit_log_record bad = {NULL, 1};
  b.records.data = &bad;
  assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_INVALID);
  bad = (quorumkit_log_record){(const uint8_t*)"x", SIZE_MAX};
  assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_INVALID);
  b.records.count = SIZE_MAX;
  assert(quorumkit_check_log(&a, &b, &offset) == QUORUMKIT_LOG_INVALID);
  assert(offset == 43);
}

static void Recording(void) {
  const uint8_t input[] = "1 owners\n2 grant 1042 7 2 90\n3 accept 1042 9 3 1\n4 end\n";
  const uint8_t gap[] = "1 owners\n3 end\n";
  const uint8_t good[] = "1 open 7 0 1 1 1 2 3\n2 end\n";
  char message[80];

  assert(quorumkit_check_history(good, sizeof(good) - 1, NULL, 0) == QUORUMKIT_HISTORY_OK);
  assert(quorumkit_check_history(input, sizeof(input) - 1, message, sizeof(message)) == QUORUMKIT_HISTORY_CONFLICT);
  assert(strcmp(message, "event 3: write without authority") == 0);
  assert(quorumkit_check_history(gap, sizeof(gap) - 1, message, sizeof(message)) == QUORUMKIT_HISTORY_INCOMPLETE);
  assert(strcmp(message, "incomplete: missing event 2") == 0);

  // Even a one-byte buffer gets a terminator. Include the zero at the
  // end of a good input to check that it cannot hide trailing data.
  assert(quorumkit_check_history(gap, sizeof(gap) - 1, message, 1) == QUORUMKIT_HISTORY_INCOMPLETE);
  assert(message[0] == '\0');
  assert(quorumkit_check_history(good, sizeof(good), NULL, 0) == QUORUMKIT_HISTORY_INVALID);
  assert(quorumkit_check_history((const uint8_t*)"\xff", 1, message, sizeof(message)) == QUORUMKIT_HISTORY_INVALID);
  assert(strcmp(message, "invalid UTF-8") == 0);
  assert(quorumkit_check_history(NULL, 0, NULL, 0) == QUORUMKIT_HISTORY_INCOMPLETE);
  assert(quorumkit_check_history(NULL, 1, NULL, 0) == QUORUMKIT_HISTORY_INVALID);
  assert(quorumkit_check_history(good, SIZE_MAX, NULL, 0) == QUORUMKIT_HISTORY_INVALID);
  assert(quorumkit_check_history(good, 1, NULL, 1) == QUORUMKIT_HISTORY_INVALID);
}

int main(void) {
  Recording();
  Prefix();
  Boundaries();
  Cuts();
  Invalid();
}
