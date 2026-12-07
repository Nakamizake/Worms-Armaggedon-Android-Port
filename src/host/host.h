/*
 * The platform below the portable host: the few things SDL3 does not cover.
 */
#ifndef WA_HOST_H
#define WA_HOST_H

#include <stddef.h>
#include <stdint.h>

/* Address space: reserve without backing, then commit read/write pages. */
void *host_reserve(size_t size);
int host_commit(void *p, size_t size);
int host_decommit(void *p, size_t size);

#endif
