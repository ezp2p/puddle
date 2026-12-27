#ifndef PUDDLE_JOIN_H
#define PUDDLE_JOIN_H

/* The new device's side of adding one of the owner's own Puddles (the wiki's protocol/own-devices). The owner makes a
 * pairing link on a device they already have (the same link a phone client uses, shown as a QR code); this device asks
 * with a key of its own, both show the same six digits, and once the owner allows it there it is handed the identity.
 * Copying the chats then is federation/own.h. */

#include "core/config.h"

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct puddle_join puddle_join;

/* Ask. `name` is what the owner sees. `check` gets the six digits. NULL with a sentence in `err`. */
puddle_join *puddle_join_start(const char *link, const char *name, char check[7], char *err, size_t errlen);

/* How it stands: 0 still waiting for the owner; 1 allowed, and the identity is now in `data_dir`; -1 it failed (declined,
 * the link is spent, ...), with a sentence in `err`. Call every second or two. */
int puddle_join_poll(puddle_join *j, const char *data_dir, char *err, size_t errlen);

/* Where the device that made the link is reached ("host:port"): what to copy from, once joined. */
const char *puddle_join_address(const puddle_join *j);

void puddle_join_free(puddle_join *j);

#ifdef __cplusplus
}
#endif
#endif
