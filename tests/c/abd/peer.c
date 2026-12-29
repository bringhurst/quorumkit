#include <assert.h>
#include <string.h>

#include "quorumkit/abd/register.h"

// Can B finish reading Steve with A offline? See InterruptedWrite in
// tests/cpp/abd/register_test.cpp. Cut power before and after publication.
static const uint8_t steve[] = "Steve";  // Include the trailing zero.
static const quorumkit_abd_bytes name = {steve, sizeof(steve)};

static quorumkit_abd_options Boards(uint64_t peer) {
  return (quorumkit_abd_options){.name = {(const uint8_t*)"sign", 4},
                                 .peer = peer,
                                 .size = 3,
                                 .writer = 0,
                                 .initial = {(const uint8_t*)"Gale", 4},
                                 .encoding = {(const uint8_t*)"bytes", 5}};
}

typedef struct {
  uint64_t generation;
  size_t size;
  uint8_t bytes[512];
} Disk;

static void Save(Disk* disk, quorumkit_abd_image save) {
  if (!save.generation) {
    assert(!save.bytes.size);
    return;
  }

  assert(save.generation == disk->generation + 1);
  assert(save.bytes.size && save.bytes.size <= sizeof(disk->bytes));
  disk->generation = save.generation;
  disk->size = save.bytes.size;
  memcpy(disk->bytes, save.bytes.data, disk->size);
}

static quorumkit_abd_step Publish(quorumkit_abd_register* handle, Disk* disk, quorumkit_abd_image save) {
  quorumkit_abd_image unused = {0};
  assert(quorumkit_abd_retry(handle, &unused) == QUORUMKIT_ABD_BUSY);
  Save(disk, save);

  quorumkit_abd_step step;
  assert(quorumkit_abd_release(handle, &step) == QUORUMKIT_ABD_OK);
  assert(quorumkit_abd_release(handle, &step) == QUORUMKIT_ABD_INVALID);
  return step;
}

static quorumkit_abd_register* Open(quorumkit_abd_options boards, Disk* disk) {
  quorumkit_abd_register* handle = NULL;
  quorumkit_abd_image save;
  if (disk->generation) {
    quorumkit_abd_image saved = {disk->generation, {disk->bytes, disk->size}};
    assert(quorumkit_abd_reopen(&boards, &saved, &handle, &save) == QUORUMKIT_ABD_OK);
    assert(!save.generation);
  } else {
    assert(quorumkit_abd_create(&boards, &handle, &save) == QUORUMKIT_ABD_OK);
    assert(save.generation == 1);
  }

  const quorumkit_abd_step step = Publish(handle, disk, save);
  assert(step.phase == QUORUMKIT_ABD_IDLE && !step.pending && !step.started && !step.completed && !step.destinations);
  return handle;
}

static void InterruptedWrite(void) {
  Disk a = {0}, b = {0}, c = {0};
  quorumkit_abd_register* alice = Open(Boards(0), &a);
  quorumkit_abd_register* bob = Open(Boards(1), &b);
  quorumkit_abd_register* carol = Open(Boards(2), &c);
  quorumkit_abd_image save;

  assert(quorumkit_abd_begin_write(alice, name, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step update = Publish(alice, &a, save);
  assert(update.started == 1 && update.pending == 1 && update.destinations == 6 && !update.completed);
  assert(update.phase == QUORUMKIT_ABD_COPY && a.generation == 2);

  assert(quorumkit_abd_begin_write(bob, name, &save) == QUORUMKIT_ABD_NOT_WRITER);
  assert(quorumkit_abd_begin_read(bob, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step query = Publish(bob, &b, save);
  assert(query.phase == QUORUMKIT_ABD_QUERY && query.destinations == 5 && query.started == 1);
  assert(quorumkit_abd_begin_read(bob, &save) == QUORUMKIT_ABD_BUSY);

  assert(quorumkit_abd_receive(alice, 1, query.packet, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step report = Publish(alice, &a, save);
  assert(report.destinations == 2 && report.pending == 1 && a.generation == 2);
  assert(quorumkit_abd_receive(bob, 2, report.packet, &save) == QUORUMKIT_ABD_OK);
  assert(Publish(bob, &b, save).phase == QUORUMKIT_ABD_QUERY);
  assert(quorumkit_abd_receive(bob, 0, report.packet, &save) == QUORUMKIT_ABD_OK);
  quorumkit_abd_close(alice);

  // A has closed. B must now get a second copy onto C before Bob can leave.
  const quorumkit_abd_step copy = Publish(bob, &b, save);
  assert(copy.phase == QUORUMKIT_ABD_COPY && b.generation == 3 && copy.destinations == 5);

  // Retrying ends the lifetime of the borrowed packet. Keep its bytes for comparison.
  uint8_t packet[512];
  assert(copy.packet.size <= sizeof(packet));
  memcpy(packet, copy.packet.data, copy.packet.size);
  assert(quorumkit_abd_retry(bob, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step retry = Publish(bob, &b, save);
  assert(retry.packet.size == copy.packet.size && !memcmp(packet, retry.packet.data, retry.packet.size));

  assert(quorumkit_abd_receive(carol, 1, retry.packet, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step ack = Publish(carol, &c, save);
  assert(c.generation == 2 && ack.destinations == 2);
  assert(quorumkit_abd_receive(bob, 2, ack.packet, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step answer = Publish(bob, &b, save);
  assert(answer.result == QUORUMKIT_ABD_READ && answer.completed == 1 && !answer.pending);
  assert(answer.tag.counter == 1 && answer.tag.writer == 0 && answer.value.size == sizeof(steve));
  assert(!memcmp(answer.value.data, steve, sizeof(steve)));

  quorumkit_abd_close(bob);
  quorumkit_abd_close(carol);
}

static void Cut(bool saved) {
  Disk disk = {0};
  quorumkit_abd_options boards = Boards(0);
  boards.size = 1;
  boards.writer = QUORUMKIT_ABD_ALL_WRITERS;
  quorumkit_abd_register* peer = Open(boards, &disk);
  quorumkit_abd_image save;
  assert(quorumkit_abd_begin_write(peer, name, &save) == QUORUMKIT_ABD_OK);
  if (saved) {
    Save(&disk, save);
  }
  quorumkit_abd_close(peer);

  peer = Open(boards, &disk);
  assert(quorumkit_abd_begin_read(peer, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step answer = Publish(peer, &disk, save);
  const quorumkit_abd_bytes expected = saved ? name : boards.initial;
  assert(answer.completed == answer.started && answer.started == (saved ? 2 : 1));
  assert(answer.value.size == expected.size && !memcmp(answer.value.data, expected.data, expected.size));

  assert(quorumkit_abd_begin_write(peer, (quorumkit_abd_bytes){0}, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step receipt = Publish(peer, &disk, save);
  assert(receipt.result == QUORUMKIT_ABD_WRITTEN && receipt.tag.counter == (saved ? 2 : 1));
  assert(!receipt.destinations && !receipt.value.size && receipt.completed == answer.started + 1);
  quorumkit_abd_close(peer);
}

// A crash after a successful write leaves a valid old disk in a backup.
// B has seen A's reservation. Restoring the backup must stop A on contact.
static void OldDisk(void) {
  Disk a = {0}, b = {0};
  quorumkit_abd_register* alice = Open(Boards(0), &a);
  quorumkit_abd_register* bob = Open(Boards(1), &b);
  Disk backup = a;

  quorumkit_abd_image save;
  assert(quorumkit_abd_begin_write(alice, name, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step update = Publish(alice, &a, save);
  assert(quorumkit_abd_receive(bob, 0, update.packet, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step ack = Publish(bob, &b, save);
  assert(quorumkit_abd_receive(alice, 1, ack.packet, &save) == QUORUMKIT_ABD_OK);
  assert(Publish(alice, &a, save).result == QUORUMKIT_ABD_WRITTEN);
  quorumkit_abd_close(alice);

  alice = Open(Boards(0), &backup);
  assert(quorumkit_abd_begin_read(alice, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step query = Publish(alice, &backup, save);
  assert(quorumkit_abd_receive(bob, 0, query.packet, &save) == QUORUMKIT_ABD_OK);
  const quorumkit_abd_step report = Publish(bob, &b, save);
  assert(quorumkit_abd_receive(alice, 1, report.packet, &save) == QUORUMKIT_ABD_LOST_RESERVATION);
  assert(quorumkit_abd_retry(alice, &save) == QUORUMKIT_ABD_STOPPED);
  assert(quorumkit_abd_begin_read(alice, &save) == QUORUMKIT_ABD_STOPPED);
  quorumkit_abd_close(alice);
  quorumkit_abd_close(bob);
}

static void LastGeneration(void) {
  Disk disk = {0};
  const quorumkit_abd_options boards = Boards(0);
  quorumkit_abd_close(Open(boards, &disk));

  // After INT64_MAX - 1 reads at A the sign still says Gale. Set the
  // generation and sequence in network order. zlib gives this Adler-32.
  assert(disk.size == 117);
  disk.generation = INT64_MAX;
  memset(disk.bytes + 61, 0xff, 16);
  disk.bytes[61] = 0x7f;
  disk.bytes[69] = 0x7f;
  disk.bytes[76] = 0xfe;
  const uint8_t checksum[] = {0xfe, 0xd0, 0x18, 0x99};
  memcpy(disk.bytes + 113, checksum, sizeof(checksum));

  quorumkit_abd_register* peer = Open(boards, &disk);
  quorumkit_abd_image save = {.generation = 9};
  assert(quorumkit_abd_begin_read(peer, &save) == QUORUMKIT_ABD_EXHAUSTED);
  assert(save.generation == 9);
  assert(quorumkit_abd_retry(peer, &save) == QUORUMKIT_ABD_STOPPED);
  quorumkit_abd_close(peer);
}

static void Limits(void) {
  quorumkit_abd_options boards = Boards(0);
  quorumkit_abd_register* peer = NULL;
  quorumkit_abd_image save = {.generation = 9};
  boards.size = UINT64_MAX;
  assert(quorumkit_abd_create(&boards, &peer, &save) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_reopen(&boards, NULL, &peer, &save) == QUORUMKIT_ABD_BAD_IMAGE);
  assert(!peer && save.generation == 9);

  boards.size = 64;
  Disk disk = {0};
  peer = Open(boards, &disk);
  const quorumkit_abd_bytes bad = {NULL, 1};
  const quorumkit_abd_bytes huge = {steve, SIZE_MAX};
  assert(quorumkit_abd_begin_write(peer, bad, &save) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_begin_write(peer, huge, &save) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_receive(peer, 1, huge, &save) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_begin_read(peer, NULL) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_retry(NULL, &save) == QUORUMKIT_ABD_INVALID);
  assert(quorumkit_abd_begin_read(peer, &save) == QUORUMKIT_ABD_OK);
  assert(Publish(peer, &disk, save).destinations == UINT64_MAX - 1);
  quorumkit_abd_close(peer);

  quorumkit_abd_image image = {disk.generation, {disk.bytes, disk.size}};
  disk.bytes[disk.size - 1] ^= 1;
  peer = NULL;
  assert(quorumkit_abd_reopen(&boards, &image, &peer, &save) == QUORUMKIT_ABD_BAD_IMAGE && !peer);
  quorumkit_abd_close(NULL);
}

int main(void) {
  InterruptedWrite();
  Cut(false);
  Cut(true);
  OldDisk();
  LastGeneration();
  Limits();
}
