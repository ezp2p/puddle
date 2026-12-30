#ifndef PUDDLE_ADDRESS_H
#define PUDDLE_ADDRESS_H

/* "host:port", parsed strictly. Nothing is looked up or resolved here: what is parsed comes from outside, and names where we
 * will connect. */

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_ADDR_MAX 128          /* "host:port", with brackets for IPv6 */
#define PUDDLE_DEFAULT_PORT 443

typedef struct {
    char host[PUDDLE_ADDR_MAX];      /* without brackets */
    unsigned port;
    char address[PUDDLE_ADDR_MAX];   /* canonical "host:port" / "[v6]:port", as it is stored and dialled */
} puddle_address;

/* Parse "host:port" (or just "host"). 0 or -1. Host is an IPv4 literal, a bracketed IPv6 literal, or a
 * DNS name (letters, digits, dots, hyphens; no empty labels). */
int puddle_address_parse(const char *text, puddle_address *out);

#ifdef __cplusplus
}
#endif
#endif
