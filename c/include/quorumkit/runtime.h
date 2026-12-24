#ifndef QUORUMKIT_RUNTIME_H
#define QUORUMKIT_RUNTIME_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Initialize the process and attach the calling thread. Keep the library
// loaded until every thread that called it has exited.
bool quorumkit_initialize(void);

#ifdef __cplusplus
}
#endif

#endif
