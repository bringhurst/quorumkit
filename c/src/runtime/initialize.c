#include <lean/lean.h>
#include <pthread.h>

#include "quorumkit/runtime.h"

// Two workers open replicas at the same time. How often should we start Lean?
// Load the modules once for the process. Give each worker its own runtime
// state and arrange to release it when that thread exits.

// Lean generates this entry point from the QuorumKit root module.
lean_obj_res initialize_quorumkit_QuorumKit(uint8_t builtin);
void lean_initialize_thread(void);
void lean_finalize_thread(void);

static pthread_once_t init_once = PTHREAD_ONCE_INIT;
static pthread_key_t worker_key;
static bool initialized;

static void finalize_worker(void* unused) {
  (void)unused;
  lean_finalize_thread();
}

static void initialize_runtime(void) {
  if (pthread_key_create(&worker_key, finalize_worker) != 0) {
    return;
  }

  lean_object* result = initialize_quorumkit_QuorumKit(1);
  if (lean_io_result_is_error(result)) {
    lean_io_result_show_error(result);
    lean_dec(result);
    pthread_key_delete(worker_key);
    return;
  }

  lean_dec(result);
  lean_io_mark_end_initialization();
  initialized = true;
}

bool quorumkit_initialize(void) {
  if (pthread_once(&init_once, initialize_runtime) != 0 || !initialized) {
    return false;
  }

  // Each host thread needs its own Lean state. A non-null key also
  // tells pthreads to run finalize_worker when this thread exits.
  if (pthread_getspecific(worker_key) == NULL) {
    if (pthread_setspecific(worker_key, &worker_key) != 0) {
      return false;
    }

    lean_initialize_thread();
  }

  return true;
}
