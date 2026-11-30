#ifndef PUDDLE_LEVEE_H
#define PUDDLE_LEVEE_H

/* This Puddle's Levee (docs/levee.md; the protocol's spec/06): the join link the owner gave, and what joining told us, kept in
 * state/levee.json in the data folder (storage/storage.h). While joined, the Levee's address is this Puddle's address (puddle_my_address says it), and
 * every request this Puddle makes goes out through the Levee (http/client.cpp asks puddle_levee_current).
 *
 * The network side (attaching, the inbox, peers) is federation/levee.cpp's; this only keeps. Thread-safe. */

#include "core/link.h"
#include "storage/storage.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_LEVEE_TOKEN_MAX 40

/* A join link: levee://host[:port]?id=<levee id>&k=<base32 sealing key>&token=<token> */
typedef struct {
    puddle_address address;
    char id[53];
    unsigned char seal_key[32];
    char token[PUDDLE_LEVEE_TOKEN_MAX + 1];
} puddle_levee_link;

/* 0, or -1 if `text` is not such a link. */
int puddle_levee_link_parse(const char *text, puddle_levee_link *out);

typedef struct {
    int joined;
    puddle_address address;        /* where the Levee is, and so where others reach us */
    char id[53];                   /* the Levee's id */
    unsigned char key[32];         /* its signing key, which custody receipts are checked against */
    unsigned char seal_key[32];    /* its sealing key, for what is its own to read */
    unsigned turn_port;            /* the relay for calls, 0 for none */
    char turn_user[48], turn_pass[48];
    uint64_t after;                /* the inbox: everything up to here was taken */
    int64_t joined_ms;
    /* The owner's choice: Pond voice goes straight to the Pond instead of through the relay (shorter, but the Pond sees our
     * address). Only puddle_levee_set_pond_voice_direct changes it; puddle_levee_save keeps what it was. */
    int pond_voice_direct;
} puddle_levee_state;

/* Read state/levee.json at start: 1 joined, 0 not, -1 damaged (treated as not joined). Sets the current state. */
int puddle_levee_load(puddle_storage *storage);
/* Save `st` (and make it current); `st->joined` 0 removes the file. 0 or -1. */
int puddle_levee_save(puddle_storage *storage, const puddle_levee_state *st);

/* Set the owner's choice for Pond voice (above) and save it. 0, or -1 if not joined or it can't be saved. */
int puddle_levee_set_pond_voice_direct(puddle_storage *storage, int direct);

/* The current state: 1 and filled while joined, else 0. */
int puddle_levee_current(puddle_levee_state *out);

/* What our Levee gave up on before we came back (spec/06, "When the Levee gives up"): a request from `from` to `target`,
 * which reached it at `received`. Kept in state/levee-dropped.json (the newest 200) until the owner clears them. 0 or -1. */
#define PUDDLE_LEVEE_DROPPED_MAX 200
typedef struct {
    char from[53];
    char target[160];
    int64_t received;
    int64_t noted;
} puddle_levee_dropped;
int puddle_levee_note_dropped(puddle_storage *storage, const char *from, const char *target, int64_t received, int64_t now_ms);
/* Up to `max` of them, oldest first: how many. */
size_t puddle_levee_dropped_list(puddle_storage *storage, puddle_levee_dropped *out, size_t max);
int puddle_levee_dropped_clear(puddle_storage *storage);

/* A test seam: when set, this Puddle never routes through a Levee even while joined (in-process tests with several Puddles
 * that share these globals). Off by default. */
void puddle_levee_set_local_only(int on);

#ifdef __cplusplus
}
#endif
#endif
