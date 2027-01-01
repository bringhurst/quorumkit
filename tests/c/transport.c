#include "quorumkit/transport.h"

#include <assert.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

// Two requests arrive in either order. Can A tell which one B answered?
// Send the answers in reverse order, lose a third and try a late reply.
typedef quorumkit_transport Transport;
typedef quorumkit_transport_event Event;

static const char a[] = "New York";
static const char b[] = "London";
static const char group[] = "night shift";
static const uint8_t payload[] = {0xff, 0, 1};

static Transport* Open(const char* name, const char* local, const char* path, uint32_t timeout) {
  Transport* result = NULL;
  assert(quorumkit_transport_open(name, local, path, timeout, &result) == QUORUMKIT_TRANSPORT_OK);
  return result;
}

static uint64_t Send(Transport* caller, const uint8_t* data, size_t size) {
  uint64_t number;
  assert(quorumkit_transport_send(caller, b, data, size, &number) == QUORUMKIT_TRANSPORT_OK);
  assert(number);
  return number;
}

static Event Next(Transport* at, Transport* other, quorumkit_transport_kind kind) {
  for (;;) {
    Event event;
    const quorumkit_transport_result result = quorumkit_transport_next(at, 1, &event);
    if (result == QUORUMKIT_TRANSPORT_OK) {
      assert(event.kind == kind);
      assert(strcmp(event.peer, kind == QUORUMKIT_TRANSPORT_REQUEST ? a : b) == 0);
      return event;
    }

    assert(result == QUORUMKIT_TRANSPORT_IDLE);
    if (other) {
      assert(quorumkit_transport_next(other, 1, &event) == QUORUMKIT_TRANSPORT_IDLE);
    }
  }
}

static void* Wake(void* handle) {
  Event event;
  assert(quorumkit_transport_next(handle, 0, &event) == QUORUMKIT_TRANSPORT_INVALID);
  quorumkit_transport_wake(handle);
  quorumkit_transport_wake(handle);
  return NULL;
}

static void RoundTrip(const char* left, const char* right) {
  Transport* caller = Open(group, a, left, 2000);
  Transport* server = Open(group, b, right, 2000);
  Transport* unchanged = caller;
  assert(quorumkit_transport_open(group, b, right, 100, &unchanged) == QUORUMKIT_TRANSPORT_LISTEN);
  assert(quorumkit_transport_open(group, b, left, 100, &unchanged) == QUORUMKIT_TRANSPORT_CONFIG);
  assert(quorumkit_transport_open(group, a, left, 0, &unchanged) == QUORUMKIT_TRANSPORT_INVALID);
  assert(unchanged == caller);

  pthread_t thread;
  assert(pthread_create(&thread, NULL, Wake, caller) == 0);
  assert(quorumkit_transport_expire(caller, 0) == QUORUMKIT_TRANSPORT_INVALID);
  assert(quorumkit_transport_expire(NULL, 1) == QUORUMKIT_TRANSPORT_INVALID);
  Event event = {.number = 123};
  assert(quorumkit_transport_next(caller, 60000, &event) == QUORUMKIT_TRANSPORT_IDLE);
  assert(pthread_join(thread, NULL) == 0 && event.number == 123);

  uint64_t number = 17;
  assert(quorumkit_transport_send(caller, a, NULL, 0, &number) == QUORUMKIT_TRANSPORT_INVALID);
  assert(quorumkit_transport_send(caller, "c", payload, 1, &number) == QUORUMKIT_TRANSPORT_INVALID);
  assert(quorumkit_transport_send(caller, b, NULL, 1, &number) == QUORUMKIT_TRANSPORT_INVALID);
  assert(quorumkit_transport_send(caller, b, payload, SIZE_MAX, &number) == QUORUMKIT_TRANSPORT_INVALID);
  assert(number == 17);

  for (int round = 0; round < 5; ++round) {
    uint8_t copy[sizeof(payload)];
    memcpy(copy, payload, sizeof(payload));
    const uint64_t first = Send(caller, copy, sizeof(copy));
    memset(copy, 0, sizeof(copy));
    const uint64_t second = Send(caller, NULL, 0);
    assert(first != second);

    Event x = Next(server, caller, QUORUMKIT_TRANSPORT_REQUEST);
    if (x.size) {
      assert(x.size == sizeof(payload) && !memcmp(x.data, payload, x.size));
    }

    Event y = Next(server, caller, QUORUMKIT_TRANSPORT_REQUEST);
    assert(x.number != y.number && x.size + y.size == sizeof(payload));
    if (y.size) {
      assert(!memcmp(y.data, payload, y.size));
    }

    assert(quorumkit_transport_expire(server, x.number) == QUORUMKIT_TRANSPORT_EXPIRED);
    assert(quorumkit_transport_reply(caller, x.number, NULL, 0) == QUORUMKIT_TRANSPORT_EXPIRED);
    assert(quorumkit_transport_reply(server, y.number, y.data, y.size) == QUORUMKIT_TRANSPORT_OK);
    assert(quorumkit_transport_reply(server, y.number, NULL, 0) == QUORUMKIT_TRANSPORT_EXPIRED);

    const uint64_t expected = y.size ? first : second;
    event = Next(caller, server, QUORUMKIT_TRANSPORT_REPLY);
    assert(event.number == expected && event.size == y.size);
    assert(!event.size || !memcmp(event.data, payload, event.size));

    assert(quorumkit_transport_reply(server, x.number, payload, x.size) == QUORUMKIT_TRANSPORT_OK);
    event = Next(caller, server, QUORUMKIT_TRANSPORT_REPLY);
    assert(event.number != expected && event.number == (x.size ? first : second));
    assert(event.size == x.size && (!event.size || !memcmp(event.data, payload, event.size)));
  }

  quorumkit_transport_close(server);
  const uint64_t lost = Send(caller, NULL, 0);
  assert(Next(caller, NULL, QUORUMKIT_TRANSPORT_LOST).number == lost);

  server = Open(group, b, right, 200);
  Send(caller, NULL, 0);
  event = Next(server, caller, QUORUMKIT_TRANSPORT_REQUEST);
  const struct timespec delay = {.tv_nsec = 250000000};
  assert(nanosleep(&delay, NULL) == 0);
  assert(quorumkit_transport_reply(server, event.number, NULL, 0) == QUORUMKIT_TRANSPORT_EXPIRED);
  assert(quorumkit_transport_next(server, 0, &event) == QUORUMKIT_TRANSPORT_IDLE);
  Next(caller, NULL, QUORUMKIT_TRANSPORT_LOST);

  quorumkit_transport_close(server);
  quorumkit_transport_close(caller);
}

static void Cancel(const char* left, const char* right) {
  Transport* caller = Open(group, a, left, 2000);
  Transport* server = Open(group, b, right, 2000);
  const uint64_t first = Send(caller, NULL, 0);
  assert(quorumkit_transport_reply(caller, first, NULL, 0) == QUORUMKIT_TRANSPORT_EXPIRED);
  assert(quorumkit_transport_cancel(caller, first) == QUORUMKIT_TRANSPORT_OK);
  assert(quorumkit_transport_cancel(caller, first) == QUORUMKIT_TRANSPORT_EXPIRED);

  const uint64_t second = Send(caller, payload, sizeof(payload));
  Event request = Next(server, caller, QUORUMKIT_TRANSPORT_REQUEST);
  assert(request.size == sizeof(payload));
  assert(quorumkit_transport_cancel(caller, request.number) == QUORUMKIT_TRANSPORT_EXPIRED);
  assert(quorumkit_transport_cancel(server, request.number) == QUORUMKIT_TRANSPORT_OK);
  assert(quorumkit_transport_reply(server, request.number, NULL, 0) == QUORUMKIT_TRANSPORT_EXPIRED);
  assert(Next(caller, server, QUORUMKIT_TRANSPORT_LOST).number == second);

  const uint64_t third = Send(caller, payload, sizeof(payload));
  request = Next(server, caller, QUORUMKIT_TRANSPORT_REQUEST);
  assert(quorumkit_transport_cancel(caller, third) == QUORUMKIT_TRANSPORT_OK);
  assert(quorumkit_transport_reply(server, request.number, NULL, 0) == QUORUMKIT_TRANSPORT_OK);

  const uint64_t last = Send(caller, payload, sizeof(payload));
  request = Next(server, caller, QUORUMKIT_TRANSPORT_REQUEST);
  assert(quorumkit_transport_reply(server, request.number, NULL, 0) == QUORUMKIT_TRANSPORT_OK);
  assert(Next(caller, server, QUORUMKIT_TRANSPORT_REPLY).number == last);
  assert(quorumkit_transport_cancel(caller, last) == QUORUMKIT_TRANSPORT_EXPIRED);

  quorumkit_transport_close(server);
  quorumkit_transport_close(caller);
}

static void Congestion(const char* left, const char* right) {
  Transport* caller = Open(group, a, left, 100);
  Transport* stalled = Open(group, b, right, 2000);
  uint64_t calls[8];
  for (int i = 0; i < 8; ++i) {
    calls[i] = Send(caller, payload, sizeof(payload));
  }

  uint64_t number = 9;
  assert(quorumkit_transport_send(caller, b, NULL, 0, &number) == QUORUMKIT_TRANSPORT_BUSY && number == 9);
  for (int i = 0; i < 8; ++i) {
    Event event = Next(caller, NULL, QUORUMKIT_TRANSPORT_TIMEOUT);
    int pos = 0;
    while (pos < 8 && calls[pos] != event.number) {
      ++pos;
    }

    assert(pos < 8 && event.size == 0);
    calls[pos] = 0;
  }

  quorumkit_transport_close(caller);
  quorumkit_transport_close(stalled);
}

enum Interruption { kHandshake, kWrite, kCancel, kOwner };

// The caller starts another large transfer as soon as the timeout
// arrives. Two 68 MiB packets cannot fit in the 128 MiB send budget.
static void Retry(const char* left, const char* right, enum Interruption stop) {
  Transport* caller = Open(group, a, left, stop == kOwner ? 60000 : 500);
  Transport* stalled = Open(group, b, right, 2000);
  const size_t size = 68 * 1024 * 1024;
  uint8_t* data = calloc(size, 1);
  assert(data);

  // With a warm connection the socket write stalls. With a new one
  // the same packet waits for the server to finish the handshake.
  if (stop != kHandshake) {
    const uint64_t first = Send(caller, NULL, 0);
    Event request = Next(stalled, caller, QUORUMKIT_TRANSPORT_REQUEST);
    assert(quorumkit_transport_reply(stalled, request.number, NULL, 0) == QUORUMKIT_TRANSPORT_OK);
    assert(Next(caller, stalled, QUORUMKIT_TRANSPORT_REPLY).number == first);
  }

  const uint64_t lost = Send(caller, data, size);
  if (stop == kOwner) {
    // The host's deadline includes time in its queue. Expire a busy
    // write without waiting for the transport's full minute to pass.
    Event event;
    assert(quorumkit_transport_next(caller, 5, &event) == QUORUMKIT_TRANSPORT_IDLE);
    assert(quorumkit_transport_expire(caller, lost) == QUORUMKIT_TRANSPORT_OK);
    assert(quorumkit_transport_expire(caller, lost) == QUORUMKIT_TRANSPORT_OK);
  }
  if (stop == kCancel) {
    // Let the socket start writing, then cancel with the receiver still
    // paused. Draining the canceled write may not deliver a late event.
    Event event;
    assert(quorumkit_transport_next(caller, 5, &event) == QUORUMKIT_TRANSPORT_IDLE);
    assert(quorumkit_transport_cancel(caller, lost) == QUORUMKIT_TRANSPORT_OK);
    assert(quorumkit_transport_cancel(caller, lost) == QUORUMKIT_TRANSPORT_EXPIRED);
    assert(quorumkit_transport_next(caller, 50, &event) == QUORUMKIT_TRANSPORT_IDLE);
  } else {
    assert(Next(caller, NULL, QUORUMKIT_TRANSPORT_TIMEOUT).number == lost);
    assert(quorumkit_transport_cancel(caller, lost) == QUORUMKIT_TRANSPORT_EXPIRED);
  }

  uint64_t retry = 0;
  assert(quorumkit_transport_send(caller, b, data, size, &retry) == QUORUMKIT_TRANSPORT_OK);
  assert(retry && retry != lost);
  assert(quorumkit_transport_expire(caller, lost) == QUORUMKIT_TRANSPORT_EXPIRED);
  assert(quorumkit_transport_expire(caller, retry) == QUORUMKIT_TRANSPORT_OK);
  assert(quorumkit_transport_cancel(caller, retry) == QUORUMKIT_TRANSPORT_OK);
  Event event;
  assert(quorumkit_transport_next(caller, 10, &event) == QUORUMKIT_TRANSPORT_IDLE);

  free(data);
  quorumkit_transport_close(caller);
  quorumkit_transport_close(stalled);
}

static void Limit(const char* left) {
  Transport* caller = Open(group, a, left, 2000);
  const size_t limit = 68 * 1024 * 1024;
  uint8_t* data = calloc(limit, 1);
  assert(data);

  uint64_t number = 0;
  assert(quorumkit_transport_send(caller, b, data, limit + 1, &number) == QUORUMKIT_TRANSPORT_INVALID);
  Send(caller, data, limit);
  assert(quorumkit_transport_send(caller, b, data, limit, &number) == QUORUMKIT_TRANSPORT_BUSY);
  assert(number == 0);

  free(data);
  quorumkit_transport_close(caller);
}

static void WrongRoute(const char* left, const char* right) {
  Transport* caller = Open(group, a, left, 2000);
  Transport* server = Open("other shift", b, right, 2000);
  Send(caller, payload, sizeof(payload));
  Next(caller, server, QUORUMKIT_TRANSPORT_LOST);
  quorumkit_transport_close(server);

  // A knows C's key too. Connecting to C on B's port must fail before
  // the transport writes the payload.
  Transport* wrong = Open(group, b, "c", 2000);
  Send(caller, payload, sizeof(payload));
  Next(caller, wrong, QUORUMKIT_TRANSPORT_AUTH);
  quorumkit_transport_close(wrong);
  quorumkit_transport_close(caller);
}

// Answer an independent TLS client. The parent checks every reply byte.
static void Serve(const char* directory) {
  Transport* server = Open(group, b, directory, 2000);
  puts("ready");
  fflush(stdout);

  Event event;
  for (int count = 0; count < 2; ++count) {
    event = Next(server, NULL, QUORUMKIT_TRANSPORT_REQUEST);
    assert(event.size == sizeof(payload) && !memcmp(event.data, payload, event.size));
    assert(quorumkit_transport_reply(server, event.number, payload, sizeof(payload)) == QUORUMKIT_TRANSPORT_OK);
  }

  assert(quorumkit_transport_next(server, 300, &event) == QUORUMKIT_TRANSPORT_IDLE);
  quorumkit_transport_close(server);
}

int main(int argc, char** argv) {
  assert(argc == 3);
  if (!strcmp(argv[1], "serve")) {
    Serve(argv[2]);
  } else if (!strcmp(argv[1], "reject")) {
    Transport* result = NULL;
    assert(quorumkit_transport_open(group, a, argv[2], 100, &result) == QUORUMKIT_TRANSPORT_CONFIG);
    assert(!result);
  } else {
    RoundTrip(argv[1], argv[2]);
    Cancel(argv[1], argv[2]);
    Congestion(argv[1], argv[2]);
    Retry(argv[1], argv[2], kHandshake);
    Retry(argv[1], argv[2], kWrite);
    Retry(argv[1], argv[2], kCancel);
    Retry(argv[1], argv[2], kOwner);
    Limit(argv[1]);
    WrongRoute(argv[1], argv[2]);
  }
}
