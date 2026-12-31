#ifndef PUDDLE_CONTEXT_H
#define PUDDLE_CONTEXT_H

/* What a running Puddle is made of, handed to everything that acts for it: the owner's routes and objects, the
 * routes other Puddles call, and the outbox's callbacks. service/server.cpp builds it. Each part is named here
 * without saying what it is, so this header needs nothing from the layers above core. */

#include "base/json.h"
#include "core/config.h"
#include "core/link.h"
#include "core/profile.h"
#include "core/devices.h"
#include "core/streams.h"
#include "storage/storage.h"

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct puddle_identity puddle_identity;
typedef struct puddle_store puddle_store;
typedef struct puddle_streams puddle_streams;
typedef struct puddle_people puddle_people;
typedef struct puddle_conversations puddle_conversations;
typedef struct puddle_groups puddle_groups;
typedef struct puddle_outbox puddle_outbox;
typedef struct puddle_files puddle_files;
typedef struct puddle_transfers puddle_transfers;
typedef struct puddle_ponds puddle_ponds;
typedef struct puddle_pond_followers puddle_pond_followers;
typedef struct puddle_calls puddle_calls;
typedef struct pp_replay puddle_replay; /* libpuddle-proto's nonce memory */
typedef struct puddle_bucket puddle_bucket;
typedef struct puddle_keyed puddle_keyed;
typedef int (*puddle_peer_key_fn)(void *user, const char *sender_id, const char *kid, unsigned char sign_pub[32]);

/* A roll of the keys that has been started and is waiting for the owner to say the new phrase is written down. */
typedef struct puddle_roll_slot puddle_roll_slot; /* api/api.h makes and frees one */

typedef struct puddle_ctx puddle_ctx;

/* What the owner does that other Puddles have to hear about: asking for a stream, answering one, a group's news,
 * a profile change, keys that rolled. federation/ carries each out (federation/courier.h); the owner's objects and
 * routes call it through the context, so they never depend on how Puddles talk to each other. Each is the
 * federation function of the same name: see there for what it returns. */
typedef struct {
    int (*request)(puddle_ctx *ctx, const puddle_link *link, const char *message, const char *profile_id,
                   char out_id[PUDDLE_USER_ID_LEN + 1], const char **code, const char **message_out);
    int (*owe)(puddle_ctx *ctx, const char *peer, puddle_owed owed);
    int (*profile_push)(puddle_ctx *ctx, const char *place);         /* the choice for a place changed: tell whoever is there */
    int (*profile_changed)(puddle_ctx *ctx, const char *profile_id); /* a profile was edited: tell every place showing it */
    int (*media_want)(puddle_ctx *ctx, const char *peer);
    int (*keys_rolled)(puddle_ctx *ctx);
    int (*group_create)(puddle_ctx *ctx, const char *name, char gid[PUDDLE_USER_ID_LEN + 1], const char **code);
    int (*group_invite)(puddle_ctx *ctx, const char *gid, const char *invitee, const char **code);
    int (*group_accept)(puddle_ctx *ctx, const char *gid, const char **code);
    int (*group_decline)(puddle_ctx *ctx, const char *gid, const char **code);
    int (*group_leave)(puddle_ctx *ctx, const char *gid, const char **code);
    int (*group_rename)(puddle_ctx *ctx, const char *gid, const char *name, const char **code);
    int (*group_remove)(puddle_ctx *ctx, const char *gid, const char *member, const char **code);
    int (*group_vote)(puddle_ctx *ctx, const char *gid, const char *member, const char **code);
    int (*group_send_event)(puddle_ctx *ctx, const char *gid, const char *event, size_t len, char id[65], int *sent, const char **code);
    int (*file_fetch)(puddle_ctx *ctx, const char *chat, const char *message, const char *file, const char **code);
    int (*file_request)(puddle_ctx *ctx, const char *chat, const char *message, const char *file, const char **code);
    int (*file_answer)(puddle_ctx *ctx, const char *chat, const char *message, const char *file, const char *peer, int yes, const char **code);
    /* `answers` (may be NULL): an entry form's answers, a JSON object; `detail` (may be NULL): for the application_* codes, the
     * Pond's answer (its form, the reason), malloc'd */
    int (*pond_join)(puddle_ctx *ctx, const puddle_link *link, const char *profile_id, const char *answers, char out_id[PUDDLE_USER_ID_LEN + 1],
                     const char **code, char **detail);
    int (*pond_send)(puddle_ctx *ctx, const char *pond, int64_t channel, const char *text, const char *files, size_t files_len,
                     int64_t reply_to, const char **code);
    int (*pond_history)(puddle_ctx *ctx, const char *pond, int64_t channel, int64_t before, int limit, char **page, size_t *len,
                        const char **code);
    int (*pond_leave)(puddle_ctx *ctx, const char *pond, const char **code);
    int (*pond_trust)(puddle_ctx *ctx, const char *pond, const char *check_code, const char **code);
    int (*pond_unlock_setup)(puddle_ctx *ctx, const char *pond, const char **code);
    int (*pond_unlock)(puddle_ctx *ctx, const char *pond, const char **code);
    int (*pond_fetch)(puddle_ctx *ctx, const char *pond, int64_t channel, int64_t message, const char *file, const char **code);
    int (*pond_admin)(puddle_ctx *ctx, const char *pond, const char *method, const char *target, const char *body, size_t len, int *status,
                      char **reply, size_t *reply_len, const char **code);
    /* calls (docs/calls.md): ring a friend (or start or join a group's call), answer, decline, hang up, and what is going on.
     * `device`: the phone that asked, NULL for the owner's device in this process; a phone then sets up its leg with
     * call_media */
    int (*call_start)(puddle_ctx *ctx, const char *peer, const char *device, char id[27], const char **code);
    int (*call_accept)(puddle_ctx *ctx, const char *id, const char *device, const char **code);
    int (*call_decline)(puddle_ctx *ctx, const char *id, const char **code);
    int (*call_end)(puddle_ctx *ctx, const char *id, const char **code);
    int (*calls_write)(puddle_ctx *ctx, const char *id, const char *user, const char *group, int limit, puddle_jw *w);
    int (*call_media)(puddle_ctx *ctx, const char *id, const char *device, const char *sdp, char **answer, int *udp, const char **code);
    int (*call_start_group)(puddle_ctx *ctx, const char *gid, const char *device, char id[27], const char **code);
    /* a Pond's voice channels (docs/ponds.md, "Voice channels"): join one, leave, muted and deafened, and which we are in */
    int (*voice_join)(puddle_ctx *ctx, const char *pond, int64_t channel, const char **code);
    int (*voice_leave)(puddle_ctx *ctx, const char **code);
    int (*voice_state)(puddle_ctx *ctx, int muted, int deafened, int camera, int screen, const char **code);
    void (*voice_write)(puddle_ctx *ctx, puddle_jw *w);
    /* a Pool's voice channels (the wiki's protocol/pools, "Voice rooms"): join one, and who is in them */
    int (*pool_voice_join)(puddle_ctx *ctx, const char *pool, const char *channel, const char **code);
    void (*pool_voice_write)(puddle_ctx *ctx, const char *pool, puddle_jw *w);
    /* direct messages through a Pond (federation/pond_dms.h): an event of ours sent as a letter; a friend offer; what waits,
     * tried now; whether the owner takes them in a Pond */
    int (*pdm_send_event)(puddle_ctx *ctx, const char *chat, const char *event, size_t len, char id[65], const char **code);
    int (*pdm_befriend)(puddle_ctx *ctx, const char *chat, const char **code);
    void (*pdm_retry)(puddle_ctx *ctx, const char *chat);
    int (*pdm_accept)(puddle_ctx *ctx, const char *pond, int accept, const char **code);
    /* a Pond's pages (the Pond's docs/design.md, "Pages"): files sent to the Pond before a page carries them (`files` as a
     * message's), and one a page carries fetched (`page`, its size as the page says) */
    int (*pond_upload)(puddle_ctx *ctx, const char *pond, const char *files, size_t files_len, const char **code);
    int (*pond_page_fetch)(puddle_ctx *ctx, const char *pond, int64_t page, const char *file, int64_t size, const char **code);
} puddle_courier;

/* What handlers can reach. */
struct puddle_ctx {
    const puddle_config *config;
    puddle_storage *storage;               /* everything kept in the data folder goes through it (storage/storage.h); NULL in tests that keep nothing */
    puddle_identity *identity;
    puddle_store *store;
    puddle_profiles *profiles;              /* the owner's profiles (core/profile.h) */
    puddle_assignments *assignments;
    puddle_streams *streams;
    puddle_devices *devices;               /* paired phones (docs/identity.md, "Devices"); NULL = none can be (tests) */
    puddle_people *people;                 /* the profiles other Puddles sent us; NULL in tests that keep none */
    puddle_conversations *conversations;   /* conversation summaries; NULL = work each out from its log every time */
    puddle_groups *groups;                 /* the group chats we are in or invited to; NULL in tests that have none */
    puddle_outbox *outbox;                 /* what we owe other Puddles; NULL in tests that do not send */
    puddle_files *files;                   /* files sent in chats (storage/files.h); NULL in tests that keep none */
    puddle_transfers *transfers;           /* fetching others' files (core/transfers.h); NULL = nothing is fetched */
    puddle_ponds *ponds;                   /* the Ponds we are in (core/ponds.h); NULL in tests that have none */
    puddle_pond_followers *pond_followers; /* a thread following each (federation/ponds.h); NULL = none are followed */
    puddle_calls *calls;                   /* calls with friends (federation/calls.h); NULL = none (off, not built, or not started) */
    void *pond_dms;                        /* direct messages through Ponds: a puddle::pdm::Store (core/pond_dms.hpp); NULL = none */
    /* this Puddle's Levee (docs/levee.md): what keeps it attached (service/levee.h), and the owner's say over it; NULL = none */
    void *levee_worker;
    int (*levee_join)(struct puddle_ctx *ctx, const char *link, char *err, size_t errlen);
    int (*levee_leave)(struct puddle_ctx *ctx, char *err, size_t errlen);
    int (*levee_attached)(struct puddle_ctx *ctx);
    /* back up to a Levee that keeps our backups (by node id), soon and on a thread of its own (service/levee_backup.h) */
    void *levee_backup_worker;
    void (*levee_backup)(struct puddle_ctx *ctx, const char *node);
    /* the copy of the history kept at those Levees (service/levee_copy.h): look again soon, something changed here */
    void *levee_copy_worker;
    void (*levee_copy)(struct puddle_ctx *ctx);
    /* behind a Levee: leave a file there, sealed under `key`, for the people in `for_ids` to fetch (spec/06, "Files"); queued */
    void (*levee_offer_file)(struct puddle_ctx *ctx, const char *file, const unsigned char key[32], const char *const *for_ids, size_t n);
    /* a file sent from behind a Levee has been fetched whole from `sender`'s Levee: tell it (spec/06) */
    void (*levee_file_fetched)(struct puddle_ctx *ctx, const char *sender, const char *file);
    void *pond_dms_worker;                 /* what sends and fetches them (federation/pond_dms.h); NULL = none */
    /* Pools (the wiki's protocol/pools): a puddle::pool::Peer (pool/peer.hpp); NULL = none */
    void *pools;
    void *pools_worker;                    /* what keeps them up to date (federation/pools.h); NULL = not running */
    puddle_peer_key_fn pool_key;           /* POOL routes: the key of a member or node of a Pool we hold; `user` is the context */
    puddle_replay *replay;                 /* one nonce memory for the whole Puddle */
    puddle_bucket *anon_bucket;            /* work done for strangers before they are authenticated; NULL = unlimited */
    puddle_keyed *access_limit;            /* requests for a stream, per requester; NULL = unlimited */
    size_t max_peers;                      /* records on file before new strangers are ignored; 0 = PUDDLE_MAX_PEERS */
    puddle_roll_slot *roll_slot;
    char device_id[17];                    /* which of the owner's devices this is (core/devsync.h); "" in tests */
    puddle_peer_key_fn peer_key;           /* PEER routes: current signing key of a known peer (puddle_streams_peer_key); NULL = none known */
    void *peer_key_user;
    int64_t (*now_ms)(void);               /* NULL = the clock; a seam for tests */
    const puddle_courier *courier;         /* how the owner's news reaches other Puddles (federation/courier.h) */
};

/* The time in milliseconds, from the context's clock when there is one (tests set it). */
int64_t puddle_ctx_now_ms(const puddle_ctx *ctx);

#ifdef __cplusplus
}
#endif
#endif
