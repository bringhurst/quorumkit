#ifndef QUORUMKIT_TRANSPORT_H
#define QUORUMKIT_TRANSPORT_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Which peer answered this call? Each route pins one certificate. The
// transport checks both names, group and call on the authenticated link.
// It carries opaque bytes. The caller decides when to retry a failed call.
typedef struct quorumkit_transport quorumkit_transport;

typedef enum {
  QUORUMKIT_TRANSPORT_OK,
  QUORUMKIT_TRANSPORT_IDLE,     // The wait ended without a packet.
  QUORUMKIT_TRANSPORT_INVALID,  // Check arguments, route or packet size.
  QUORUMKIT_TRANSPORT_BUSY,     // The transport refused to queue the packet.
  QUORUMKIT_TRANSPORT_EXPIRED,  // No matching call awaits this action.
  QUORUMKIT_TRANSPORT_CONFIG,   // Check roster, credentials and TLS provider.
  QUORUMKIT_TRANSPORT_LISTEN,   // Cannot bind the local address.
  QUORUMKIT_TRANSPORT_STOPPED,  // Close the transport. Discard pending calls.
} quorumkit_transport_result;

typedef enum {
  QUORUMKIT_TRANSPORT_REQUEST,  // Use this local number to reply once.
  QUORUMKIT_TRANSPORT_REPLY,    // Matches a successful send.
  QUORUMKIT_TRANSPORT_LOST,     // Connection, packet or delivery failure.
  QUORUMKIT_TRANSPORT_TIMEOUT,  // The call ran out of time.
  QUORUMKIT_TRANSPORT_AUTH,     // TLS or identity check failed.
} quorumkit_transport_kind;

typedef struct {
  quorumkit_transport_kind kind;
  uint64_t number;
  const char* peer;
  const uint8_t* data;
  size_t size;
} quorumkit_transport_event;

// Open a TLS 1.3 listener for one group and peer. The host controls the
// directory. Each line of peers gives an IP, port, certificate filename
// and peer name separated by spaces. Pin distinct self-signed ML-DSA-65
// certificates. Put only the local PEM key in identity.key. Use private
// files and a separate key for each peer. Reopen to change the roster.
// Names take 1 to 256 bytes. The call timeout is 1 to 60000 ms.
// Use one owner thread. Only OK sets an output.
quorumkit_transport_result quorumkit_transport_open(const char* group, const char* local, const char* directory,
                                                    uint32_t timeout_ms, quorumkit_transport** out);

// Queue a copy of up to 68 MiB. Save the returned number with the call.
// Keep calling next for I/O. Each accepted call ends in one REPLY, LOST,
// TIMEOUT or AUTH event unless canceled or the transport stops or closes.
quorumkit_transport_result quorumkit_transport_send(quorumkit_transport* transport, const char* peer,
                                                    const uint8_t* data, size_t size, uint64_t* number);

// Drive I/O for up to wait_ms. Zero makes a nonblocking pass. The name
// and bytes last until the next call to quorumkit_transport_next or close.
// On failure events peer names the intended destination and size is zero.
// The transport frees its request copy before reporting a call result.
// A timeout can wait for a canceled socket write to return its buffer.
quorumkit_transport_result quorumkit_transport_next(quorumkit_transport* transport, uint32_t wait_ms,
                                                    quorumkit_transport_event* out);

// Queue a copy of the reply. A refused or unanswered request expires on
// its original deadline. Never send a reply after an application failure.
quorumkit_transport_result quorumkit_transport_reply(quorumkit_transport* transport, uint64_t number,
                                                     const uint8_t* data, size_t size);

// End the wait for an outgoing call now. Use this when the host deadline
// includes time queued before send. Keep driving next for the terminal
// event. TIMEOUT follows release of the request buffer. An earlier failure
// can still win. EXPIRED means no outgoing call matches the number.
quorumkit_transport_result quorumkit_transport_expire(quorumkit_transport* transport, uint64_t number);

// Drop an outgoing call or an unanswered request. OK means no more events
// for this number here. A remote peer may already have acted on the call.
// Keep driving I/O to release buffers on canceled reads and writes.
quorumkit_transport_result quorumkit_transport_cancel(quorumkit_transport* transport, uint64_t number);

// Wake the owner from another thread. Stop all wake calls before close.
// A wake can end next with IDLE. Multiple wakes can share one notification.
void quorumkit_transport_wake(quorumkit_transport* transport);

// Cancel outstanding work, release the listener and discard pending events.
void quorumkit_transport_close(quorumkit_transport* transport);

#ifdef __cplusplus
}
#endif

#endif
