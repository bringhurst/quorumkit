#ifndef QUORUMKIT_ABD_SIMULATION_H_
#define QUORUMKIT_ABD_SIMULATION_H_

#include "quorumkit/abd/register.h"

#ifdef __cplusplus
extern "C" {
#endif

// Alice writes Steve while B and C are offline. She gets no receipt.
// Reopen B and read through A and B. Bob can still find Steve. See
// Attiya, Bar-Noy and Dolev, section 4, on the reader's second trip.
typedef struct quorumkit_abd_simulation quorumkit_abd_simulation;

typedef struct {
  uint64_t group;
  quorumkit_abd_request request;
} quorumkit_abd_sim_call;

typedef struct {
  quorumkit_abd_result kind;  // READ or WRITTEN.
  quorumkit_abd_tag tag;
  quorumkit_abd_bytes value;  // Read bytes last until the next call on this group.
} quorumkit_abd_sim_result;

// Open 1 to 64 peers with private in-memory disks on one thread. Choose
// a writer or QUORUMKIT_ABD_ALL_WRITERS. Replay the same calls and seed
// for the same packet delays. Borrow inputs only for the duration of the
// call. Only OK sets an output. Close the group on STOPPED.
quorumkit_abd_status quorumkit_abd_sim_open(uint64_t peers, quorumkit_abd_peer writer, quorumkit_abd_bytes initial,
                                            uint64_t seed, quorumkit_abd_simulation** out);
void quorumkit_abd_sim_close(quorumkit_abd_simulation* sim);

// Each peer can serve its neighbors during one local call. Starting a
// new call replaces that peer's last answer. BUSY and NOT_WRITER refuse
// admission. Keep the call number to wait for an admitted operation.
quorumkit_abd_status quorumkit_abd_sim_begin_read(quorumkit_abd_simulation* sim, quorumkit_abd_peer peer,
                                                  quorumkit_abd_sim_call* out);
quorumkit_abd_status quorumkit_abd_sim_begin_write(quorumkit_abd_simulation* sim, quorumkit_abd_peer peer,
                                                   quorumkit_abd_bytes value, quorumkit_abd_sim_call* out);

// Deliver packets across the group. Wait for 1 to 60,000 virtual ms.
// If the network empties, retry this request once per wait. INCOMPLETE
// means time ran out. A write can still take effect. Wait again with
// the same call. A later call at this peer or a crash invalidates it.
quorumkit_abd_status quorumkit_abd_sim_wait(quorumkit_abd_simulation* sim, quorumkit_abd_sim_call call,
                                            uint64_t timeout_ms, quorumkit_abd_sim_result* out);

// A crash loses local calls and answers. Packets in flight can still
// arrive. Drop packets to offline peers and packets that would put
// more than 64 MiB on the network. Restart from the last disk image.
quorumkit_abd_status quorumkit_abd_sim_crash(quorumkit_abd_simulation* sim, quorumkit_abd_peer peer);
quorumkit_abd_status quorumkit_abd_sim_restart(quorumkit_abd_simulation* sim, quorumkit_abd_peer peer);

#ifdef __cplusplus
}
#endif

#endif  // QUORUMKIT_ABD_SIMULATION_H_
