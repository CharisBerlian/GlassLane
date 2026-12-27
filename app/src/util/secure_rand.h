#ifndef SC_SECURE_RAND_H
#define SC_SECURE_RAND_H

#include "common.h"

#include <stdbool.h>
#include <stddef.h>

/**
 * Fill the buffer with random bytes suitable for secrets
 *
 * Contrary to sc_rand, the result is not predictable.
 */
bool
sc_secure_rand(void *buf, size_t len);

#endif
