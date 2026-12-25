#include "pair.h"

#include <assert.h>
#include <openssl/evp.h>
#include <stdint.h>
#include <string.h>

#include "vector.h"

// A, B and D signed Steve and a zero byte. What about C? C's keys
// must still appear in the drawing under every signature. Check the
// ordered SHA3-512 fingerprints before reproducing the three votes.
int main(void) {
  read_moon();
  TestSigner* keys[4];
  for (uint8_t seat = 0; seat < 4; ++seat) {
    uint8_t pair[kEdKey + kMlKey];
    keys[seat] = test_signer(seat, pair);
    assert(sizeof(pair) == sizeof(kRoster[seat]) && !memcmp(pair, kRoster[seat], sizeof(pair)));

    uint8_t label[64];
    size_t size = 0;
    assert(EVP_Q_digest(NULL, "SHA3-512", NULL, pair, sizeof(pair), label, &size) == 1 && size == sizeof(label));
    assert(!memcmp(label, kVotes + 40 + seat * size, size));
  }

  // Sign the common body followed by one seat. The first byte of the
  // receipt counts signers. It belongs to the envelope alone.
  const uint8_t seats[] = {0, 1, 3};
  uint8_t text[51 + 4 + 4 * 64 + 6 + 1];
  memcpy(text, kVotes + 1, sizeof(text) - 1);
  const uint8_t* cursor = kVotes + sizeof(text);
  assert(kVotes[0] == sizeof(seats));
  for (size_t i = 0; i < sizeof(seats); ++i) {
    const uint8_t seat = seats[i];
    assert(*cursor++ == seat);
    text[sizeof(text) - 1] = seat;

    uint8_t signature[kEdSignature + kMlSignature];
    sign_pair(keys[seat], text, sizeof(text), signature);
    assert(!memcmp(signature, cursor, sizeof(signature)));
    cursor += sizeof(signature);
  }
  assert(cursor == kVotes + sizeof(kVotes));

  for (size_t i = 0; i < 4; ++i) {
    free_signer(keys[i]);
  }
}
