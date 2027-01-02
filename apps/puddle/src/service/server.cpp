#include "core/devsync.h"
#include "federation/own.h"
#include "service/server.h"

#include "core/levee.h"
#include "service/levee.h"
#include "service/levee_backup.h"
#include "service/levee_copy.h"

#include "core/account.h"
#include "core/account_import.h"
#include "events/message.h"
#include "core/auth.h"
#include "http/http.h"
#include "core/identity.h"
#include "federation/flow.h"
#include "federation/keysync.h"
#include "base/log.h"
#include "platform/clock.h"
#include "core/outbox.h"
#include "core/profile.h"
#include "http/reqsig.h"
#include "http/router.h"
#include "http/serve.h"
#include "storage/store.h"
#include "storage/files.h"
#include "storage/migrate.h"
#include "core/backup.h"
#include "core/transfers.h"
#include "federation/files.h"
#include "federation/groupflow.h"
#include "core/conversations.h"
#include "core/group.h"
#include "core/keyring.h"
#include "core/people.h"
#include "core/streams.h"
#include "http/tls.h"
#include "platform/net.h"
#include "platform/process.h"
#include "service/routes.h"
#include "federation/courier.h"
#include "federation/pond_dms.h"
#include "core/pond_dms.hpp"
#include "api/api.h"
#include "federation/sender.h"
#include "core/ponds.h"
#include "federation/ponds.h"
#include "federation/pools.h"
#include "federation/calls.h"
#include "wire/wireprofile.h"

#include <errno.h>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <new>
#include <system_error>
#include <thread>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <time.h>

#define MAX_CONNECTIONS 64
#define IO_TIMEOUT_SEC 10
#define REQUEST_DEADLINE_SEC 15

/* A wait on a condition variable while holding `mu`, which is locked and unlocked by hand around it. */
static void wait_on(std::condition_variable &cv, std::mutex &mu)
{
    std::unique_lock<std::mutex> held(mu, std::adopt_lock);
    cv.wait(held);
    held.release(); /* still locked: the caller unlocks it */
}

struct puddle_server {
    puddle_config cfg;
    puddle_storage *storage; /* the data folder: everything below keeps what it keeps through it */
    SSL_CTX *tls;
    puddle_store *store;
    puddle_auth *auth;
    puddle_identity *identity;
    char migration_backup[1024]; /* puddle_server_migration_backup */
    puddle_profiles *profiles;
    puddle_assignments *assignments;
    puddle_streams *streams;
    puddle_devices *devices;
    puddle_people *people;
    puddle_conversations *conversations;
    puddle_groups *groups;
    puddle_outbox *outbox;
    puddle_files *files;
    puddle_transfers *transfers;
    puddle_ponds *ponds;
    std::unique_ptr<puddle::pdm::Store> pond_dms; /* direct messages through Ponds (core/pond_dms.hpp) */
    puddle_outbox_hooks fetch_hooks; /* how downloads reach other Puddles: as the outbox does */
    puddle_levee_fetcher levee_fetcher; /* and from a sender's Levee, when a file waits there (service/levee.h) */
    puddle_bucket *anon_bucket;
    puddle_keyed *access_limit;
    puddle_replay *replay;
    puddle_roll_slot *roll_slot;
    puddle_ctx ctx;
    puddle_router router;
    puddle_sock listener;
    puddle_waker stop; /* tripped by puddle_server_stop, which may be called from a signal handler */
    std::mutex mu;
    std::condition_variable drained;
    int active;
};

typedef struct {
    puddle_server *srv;
    puddle_sock sock;
    char peer[64];
} conn;

/* a profile kept in a stream record from before core/people.h, moved to its person record: the one they show us directly */
static int keep_old_profile(void *user, const char *id, const char *json, size_t len, int64_t updated_ms)
{
    return puddle_people_set_profile((puddle_people *)user, id, PUDDLE_PEOPLE_DM, json, len, NULL, updated_ms);
}

/* Profiles have just moved into the data folder. Before, `old_default` was shown to everyone the owner had chosen no
 * profile for: keep showing it to those who have it already (every stream not closed, every group we are in), so that
 * nobody's view of the owner changes. From now on, a new person or group sees a profile only once one is chosen. */
static void keep_old_default(puddle_server *s, const char *old_default)
{
    char place[PUDDLE_PLACE_MAX], have[PUDDLE_PROFILE_ID_MAX + 1], err[300];
    int kept = 0;
    puddle_stream *sl;
    size_t sn;
    if (puddle_streams_list(s->streams, &sl, &sn) == 0) {
        for (size_t i = 0; i < sn; i++)
            if (sl[i].state != PUDDLE_STREAM_CLOSED && !sl[i].provisional && puddle_place_dm(sl[i].id, place) == 0 &&
                puddle_assignments_get(s->assignments, place, have) != 0 &&
                puddle_assignments_set(s->assignments, place, old_default, err, sizeof err) == 0)
                kept++;
        puddle_stream_list_free(sl, sn);
    }
    puddle_group *gl;
    size_t gn;
    if (puddle_groups_list(s->groups, &gl, &gn) == 0) {
        for (size_t i = 0; i < gn; i++)
            if (gl[i].my == PUDDLE_GROUP_IN && puddle_place_group(gl[i].id, place) == 0 && puddle_assignments_get(s->assignments, place, have) != 0 &&
                puddle_assignments_set(s->assignments, place, old_default, err, sizeof err) == 0)
                kept++;
        puddle_group_list_free(gl, gn);
    }
    if (kept)
        puddle_log(PUDDLE_LOG_INFO, "profile '%s' stays shown in the %d place%s that saw it before; anywhere new sees a profile only once you choose one",
                   old_default, kept, kept == 1 ? "" : "s");
}

/* The outbox's view of the streams: where a peer is, whether its certificate is the one we know, and what to
 * do when something reaches an end. (Acting on the ends is roadmap 3.5; for now they are logged.) */
static int ob_addresses(void *user, const char *peer, puddle_address *out, int max)
{
    puddle_stream st;
    if (puddle_streams_get(((puddle_server *)user)->streams, peer, &st) != 0)
        return 0;
    int n = 0;
    for (int i = 0; i < st.naddr && n < max; i++)
        if (puddle_address_parse(st.addresses[i], &out[n]) == 0)
            n++;
    puddle_stream_free(&st);
    return n;
}

static int ob_peer_key(void *user, const char *peer, unsigned char pub[32])
{
    return puddle_streams_current_key(((puddle_server *)user)->streams, peer, pub);
}

static int ob_seal_key(void *user, const char *peer, unsigned char pub[32])
{
    return puddle_streams_seal_key(((puddle_server *)user)->streams, peer, pub);
}

static int ob_peer_levee(void *user, const char *peer, char id[53], unsigned char key[32])
{
    return puddle_streams_levee(((puddle_server *)user)->streams, peer, id, key);
}

static void ob_done(void *user, const puddle_ob_item *it, puddle_ob_outcome outcome, const puddle_net_reply *reply)
{
    puddle_flow_done(&((puddle_server *)user)->ctx, it, outcome, reply);
    puddle_log(outcome == PUDDLE_OB_DELIVERED ? PUDDLE_LOG_INFO : PUDDLE_LOG_WARN, "outbox: %s to %.12s… %s%s%s", it->kind, it->peer,
               outcome == PUDDLE_OB_DELIVERED ? "delivered" : "failed",
               outcome == PUDDLE_OB_DELIVERED ? "" : ": ", outcome == PUDDLE_OB_DELIVERED ? "" : it->reason);
}

static void seterr(char *err, size_t n, const char *fmt, ...)
{
    if (!err || !n)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}

static int open_listener(puddle_server *s, char *err, size_t errlen)
{
    return puddle_sock_listen(s->cfg.address, s->cfg.port, &s->listener, err, errlen);
}

static puddle_server_progress_fn g_progress;
static void *g_progress_user;

void puddle_server_on_progress(puddle_server_progress_fn fn, void *user)
{
    g_progress = fn;
    g_progress_user = user;
}

const char *puddle_server_migration_backup(puddle_server *s)
{
    return s->migration_backup;
}

/* The data folder brought up to the format this Puddle keeps (storage/migrate.h), after a backup of it beside the data folder:
 * "<data folder>-before-encryption.puddle" (to version 1, from before encryption at rest), "-before-version-<n>.puddle" after.
 * Anything that stops it is carried on from at the next start; meanwhile what is
 * still in the clear is read as it is, so the Puddle starts either way. */
static void migrate(puddle_server *s)
{
    puddle_migrate_hooks h = {};
    h.user = s;
    h.backup = [](void *user, int to, char *path, size_t pathlen, char *err, size_t errlen) {
        puddle_server *srv = (puddle_server *)user;
        std::string dir = srv->cfg.data_dir;
        while (dir.size() > 1 && (dir.back() == '/' || dir.back() == '\\'))
            dir.pop_back();
        if (to == 1)
            snprintf(path, pathlen, "%s-before-encryption.puddle", dir.c_str());
        else
            snprintf(path, pathlen, "%s-before-version-%d.puddle", dir.c_str(), to);
        puddle_log(PUDDLE_LOG_INFO, "backing everything up first, to %s", path);
        return puddle_backup_write_with(&srv->cfg, srv->storage, srv->identity, path, NULL, NULL, err, errlen);
    };
    h.progress = [](void *, const char *stage, uint64_t done, uint64_t total) {
        if (g_progress)
            g_progress(g_progress_user, stage, done, total);
        return 0;
    };
    h.import_state = [](void *user, int64_t ts, int (*step)(void *, uint64_t, uint64_t), void *ctx, char *err, size_t errlen) {
        return puddle_account_import_state(((puddle_server *)user)->storage, ts, step, ctx, err, errlen);
    };
    h.count_names = [](void *user) { return puddle_ponds_legacy_count(((puddle_server *)user)->storage); };
    h.move_names = [](void *user, int (*step)(void *), void *ctx, char *err, size_t errlen) {
        int rc = puddle_ponds_move_legacy(((puddle_server *)user)->storage, step, ctx);
        if (rc < 0)
            snprintf(err, errlen, "cannot name the Ponds' folders by their tags: %s", strerror(errno));
        return rc;
    };
    char err[512] = "";
    int rc = puddle_migrate(s->storage, s->store, &h, s->migration_backup, sizeof s->migration_backup, err, sizeof err);
    if (rc != 0)
        puddle_log(PUDDLE_LOG_WARN, "could not bring the data folder up to date (%s): trying again next start; until then what "
                   "is in the clear is read as it is", err);
}

puddle_server *puddle_server_create(const puddle_config *cfg, char *err, size_t errlen)
{
    return puddle_server_create_unlocked(cfg, NULL, err, errlen);
}

puddle_server *puddle_server_create_unlocked(const puddle_config *cfg, const unsigned char *hk, char *err, size_t errlen)
{
    puddle_ignore_broken_pipe();

    puddle_server *s = new (std::nothrow) puddle_server();
    if (!s) {
        seterr(err, errlen, "out of memory");
        return NULL;
    }
    s->cfg = *cfg;
    s->listener = PUDDLE_SOCK_NONE;
    s->stop.read_end = s->stop.write_end = PUDDLE_SOCK_NONE;

    s->storage = puddle_storage_open_files(cfg->data_dir, err, errlen); /* opening it makes nothing */
    if (!s->storage)
        goto fail;
    s->store = puddle_store_open_with(s->storage, cfg->data_dir, err, errlen); /* before anything is read: it holds the lock */
    if (!s->store)
        goto fail;
    { /* what a write cut off (a crash, a flat battery) left behind, to the trash (storage/storage.h) */
        puddle_trash_report t;
        if (puddle_storage_trash_leftovers(s->storage, 60 * 1000, &t) != 0)
            puddle_log(PUDDLE_LOG_WARN, "some unfinished files left by an earlier run could not be moved to the trash");
        if (t.moved || t.duplicates)
            puddle_log(PUDDLE_LOG_INFO, "moved %llu unfinished file%s (%llu bytes) left by an earlier run to %s/%s%s", (unsigned long long)t.moved,
                       t.moved == 1 ? "" : "s", (unsigned long long)t.moved_bytes, cfg->data_dir, PUDDLE_TRASH_DIR,
                       t.duplicates ? " (and deleted some it had already)" : "");
        if (t.files)
            puddle_log(PUDDLE_LOG_INFO, "the trash (%s/%s) holds %llu file%s, %llu bytes: nothing in it is needed, empty it when you like",
                       cfg->data_dir, PUDDLE_TRASH_DIR, (unsigned long long)t.files, t.files == 1 ? "" : "s", (unsigned long long)t.bytes);
    }
    if (hk) {
        puddle_storage_set_history_key(s->storage, hk);
        int sealed = puddle_storage_seal_pending(s->storage);
        if (sealed > 0)
            puddle_log(PUDDLE_LOG_INFO, "encrypted %d file%s that were kept in the clear", sealed, sealed == 1 ? "" : "s");
        else if (sealed < 0)
            puddle_log(PUDDLE_LOG_WARN, "some files that should be encrypted could not be (trying again next start)");
    } else {
        puddle_log(PUDDLE_LOG_WARN, "the data folder is not encrypted: this Puddle has no way to unlock it yet");
    }
    s->auth = puddle_auth_open_with(s->storage, err, errlen);
    if (!s->auth)
        goto fail;
    s->identity = puddle_identity_open_with(s->storage, err, errlen);
    if (!s->identity)
        goto fail;
    {
        char uid[PUDDLE_USER_ID_LEN + 1];
        puddle_identity_id(s->identity, uid);
        puddle_log(PUDDLE_LOG_INFO, "identity %s", uid);
    }
    if (puddle_migrate_version(s->storage, NULL) > PUDDLE_SCHEMA_VERSION) { /* written by a newer Puddle: this one would spoil it */
        seterr(err, errlen, "%s is in a newer format (version %d) than this Puddle knows (%d): start the newer Puddle",
               cfg->data_dir, puddle_migrate_version(s->storage, NULL), PUDDLE_SCHEMA_VERSION);
        goto fail;
    }
    { /* every event of the account log is signed by this identity (core/account.h) */
        puddle_account *acct = puddle_account_of(s->storage);
        if (!acct) {
            seterr(err, errlen, "cannot read the account log in %s", cfg->data_dir);
            goto fail;
        }
        puddle_account_set_signer(
            acct,
            [](void *user, const char *event, size_t len, char *out, size_t outlen) {
                char sig[PUDDLE_SIG_TEXT_MAX];
                if (puddle_text_sign((puddle_identity *)user, "puddle-account-v1\n", event, len, sig) != 0 || strlen(sig) >= outlen)
                    return -1;
                memcpy(out, sig, strlen(sig) + 1);
                return 0;
            },
            s->identity);
    }
    if (hk) {
        if (puddle_keyring_exists(s->storage)) { /* so it can prove itself while locked (service/locked.h) */
            char uid[PUDDLE_USER_ID_LEN + 1], why[300] = "";
            pp_signer me;
            puddle_identity_id(s->identity, uid);
            me.id = uid;
            puddle_identity_public(s->identity, me.pub, NULL, NULL);
            me.user = s->identity;
            me.sign = [](void *user, const void *data, size_t len, unsigned char sig[64]) {
                return puddle_identity_sign((puddle_identity *)user, data, len, sig);
            };
            if (puddle_keyring_certify(s->storage, hk, &me, why, sizeof why) != 0)
                puddle_log(PUDDLE_LOG_WARN, "a phone won't be able to unlock this Puddle: %s", why);
        }
        migrate(s);
    } else {
        puddle_migrate_unkeyed(s->storage);
        if (puddle_legacy_state(s->storage) > 0) { /* the account log needs no key: brought in now, encrypted later */
            char why[300] = "";
            if (puddle_account_import_state(s->storage, puddle_wall_ms(), NULL, NULL, why, sizeof why) != 0)
                puddle_log(PUDDLE_LOG_WARN, "could not bring state/ into the account log: %s", why);
        }
    }
    if (puddle_legacy_state(s->storage) > 0) { /* what is in state/ is read from the account log now: without it, it would be lost */
        seterr(err, errlen, "%s/state could not be brought into the account log (see the log above): not starting without it",
               cfg->data_dir);
        goto fail;
    }
    char old_default[PUDDLE_PROFILE_ID_MAX + 1];
    s->profiles = puddle_profiles_open_with(cfg, s->storage, old_default, err, errlen);
    if (!s->profiles)
        goto fail;
    s->assignments = puddle_assignments_open_with(s->storage, err, errlen);
    if (!s->assignments)
        goto fail;
    if (puddle_levee_load(s->storage) < 0) /* behind a Levee: our address is its (core/levee.h) */
        puddle_log(PUDDLE_LOG_WARN, "state/levee.json is damaged: not using a Levee until one is joined again");
    s->streams = puddle_streams_open_with(s->storage, err, errlen);
    if (!s->streams)
        goto fail;
    s->devices = puddle_devices_open_with(s->storage, err, errlen);
    if (!s->devices)
        goto fail;
    s->people = puddle_people_open_with(s->storage, err, errlen);
    if (!s->people)
        goto fail;
    s->files = puddle_files_open_with(s->storage, err, errlen);
    if (!s->files)
        goto fail;
    s->conversations = puddle_conversations_open_with(s->storage, err, errlen);
    if (!s->conversations)
        goto fail;
    puddle_store_on_append(
        s->store,
        [](void *user, const char *chat) {
            puddle_server *s = (puddle_server *)user;
            puddle_conversations_appended(s->conversations, chat);
            if (s->ctx.levee_copy)
                s->ctx.levee_copy(&s->ctx); /* the copy at a Levee follows as things arrive */
        },
        s);
    {
        int moved = puddle_streams_take_profiles(s->streams, keep_old_profile, s->people);
        if (moved > 0)
            puddle_log(PUDDLE_LOG_INFO, "moved %d profile%s from stream records to people", moved, moved == 1 ? "" : "s");
        else if (moved < 0)
            puddle_log(PUDDLE_LOG_WARN, "some profiles could not be moved out of their stream records; trying again next start");
    }
    s->groups = puddle_groups_open_with(s->storage, err, errlen);
    if (!s->groups)
        goto fail;
    if (old_default[0])
        keep_old_default(s, old_default);
    s->replay = puddle_replay_new(0);
    if (!s->replay) {
        seterr(err, errlen, "out of memory");
        goto fail;
    }
    {
        puddle_outbox_hooks hooks = { .send = puddle_federation_send, .identity = s->identity, .addresses = ob_addresses, .peer_key = ob_peer_key,
                                      .seal_key = ob_seal_key, .peer_levee = ob_peer_levee, .done = ob_done, .user = s };
        s->outbox = puddle_outbox_open_with(s->storage, &hooks, err, errlen);
        if (!s->outbox)
            goto fail;
        s->fetch_hooks = hooks;
        s->fetch_hooks.done = NULL;
        s->levee_fetcher.ctx = &s->ctx;
        s->levee_fetcher.hooks = &s->fetch_hooks;
        puddle_transfer_hooks th = { .get = puddle_levee_fetch, .user = &s->levee_fetcher, .now_ms = NULL,
                                     .finished = puddle_file_finished, .finished_user = &s->ctx };
        s->transfers = puddle_transfers_open_with(s->storage, s->files, &th, err, errlen);
        if (!s->transfers)
            goto fail;
    }
    s->ponds = puddle_ponds_open_with(s->storage, puddle_profile_wire_clean, err, errlen);
    if (!s->ponds)
        goto fail;
    {
        std::string why;
        s->pond_dms = puddle::pdm::Store::open(s->storage, why);
        if (!s->pond_dms) {
            seterr(err, errlen, why.c_str());
            goto fail;
        }
    }
    /* checking a stranger's key chain costs signatures: 50 a second on average, 100 in a burst. A requester
     * may ask five times an hour. */
    s->anon_bucket = puddle_bucket_new(50, 100);
    s->access_limit = puddle_keyed_new(1024, 5, 3600 * 1000LL);
    if (!s->anon_bucket || !s->access_limit) {
        seterr(err, errlen, "out of memory");
        goto fail;
    }
    s->roll_slot = puddle_roll_slot_new();
    if (!s->roll_slot) {
        seterr(err, errlen, "out of memory");
        goto fail;
    }
    s->ctx = (puddle_ctx){ .config = &s->cfg, .storage = s->storage, .identity = s->identity, .store = s->store, .profiles = s->profiles,
                           .assignments = s->assignments, .streams = s->streams, .devices = s->devices, .people = s->people, .conversations = s->conversations, .groups = s->groups, .outbox = s->outbox, .files = s->files, .transfers = s->transfers, .ponds = s->ponds, .pond_dms = s->pond_dms.get(), .replay = s->replay,
                           .anon_bucket = s->anon_bucket, .access_limit = s->access_limit, .roll_slot = s->roll_slot,
                           .peer_key = puddle_streams_peer_key, .peer_key_user = s->streams, .courier = &puddle_federation_courier };
    if (puddle_own_device_id(s->storage, s->ctx.device_id) != 0) {
        seterr(err, errlen, "cannot keep this device's id");
        goto fail;
    }
    puddle_pools_open(&s->ctx);
    s->router = (puddle_router){ .ctx = &s->ctx };
    s->router.routes = puddle_all_routes(&s->router.count);
    {
        size_t np = puddle_profiles_ids(s->profiles, NULL, 0);
        puddle_log(PUDDLE_LOG_INFO, "%zu profile%s in %s/profiles", np, np == 1 ? "" : "s", cfg->dir);
        /* a profile edited by hand while we were stopped: everyone shown it hears, as after an edit in the app */
        char edited[PUDDLE_MAX_PROFILES][PUDDLE_PROFILE_ID_MAX + 1];
        size_t ne = puddle_profiles_take_edited(s->profiles, edited, PUDDLE_MAX_PROFILES);
        for (size_t i = 0; i < ne && i < PUDDLE_MAX_PROFILES; i++)
            if (s->ctx.courier->profile_changed(&s->ctx, edited[i]) != 0)
                puddle_log(PUDDLE_LOG_WARN, "profile '%s' changed while Puddle was stopped, but not everyone shown it could be told", edited[i]);
    }
    s->tls = puddle_tls_context(cfg->dir, err, errlen);
    if (!s->tls)
        goto fail;
    if (open_listener(s, err, errlen) != 0)
        goto fail;
    if (puddle_waker_open(&s->stop) != 0) {
        seterr(err, errlen, "cannot make the stop signal: %s", strerror(errno));
        goto fail;
    }

    if (strchr(cfg->address, ':'))
        puddle_log(PUDDLE_LOG_INFO, "listening on https://[%s]:%u", cfg->address, cfg->port);
    else
        puddle_log(PUDDLE_LOG_INFO, "listening on https://%s:%u", cfg->address, cfg->port);
    return s;
fail:
    puddle_server_destroy(s);
    return NULL;
}

puddle_store *puddle_server_store(puddle_server *s)
{
    return s->store;
}

puddle_profiles *puddle_server_profiles(puddle_server *s)
{
    return s->profiles;
}

const char *puddle_server_owner_token(puddle_server *s)
{
    return puddle_auth_token(s->auth);
}

puddle_ctx *puddle_server_context(puddle_server *s)
{
    return &s->ctx;
}

puddle_identity *puddle_server_identity(puddle_server *s)
{
    return s->identity;
}

puddle_assignments *puddle_server_assignments(puddle_server *s)
{
    return s->assignments;
}

puddle_streams *puddle_server_streams(puddle_server *s)
{
    return s->streams;
}

puddle_people *puddle_server_people(puddle_server *s)
{
    return s->people;
}

puddle_groups *puddle_server_groups(puddle_server *s)
{
    return s->groups;
}

int puddle_server_take_file(puddle_server *s, int fd, char id[65])
{
    char token[PUDDLE_UPLOAD_TOKEN_LEN + 1];
    int r = puddle_files_upload_adopt(s->files, fd, puddle_files_max_size(&s->cfg), token, NULL);
    if (r != 0)
        return r;
    if (puddle_files_upload_finish(s->files, token, id) != 0) {
        puddle_files_upload_cancel(s->files, token);
        return -1;
    }
    return 0;
}

puddle_calls *puddle_server_calls(puddle_server *s)
{
    return s ? s->ctx.calls : NULL;
}

puddle_outbox *puddle_server_outbox(puddle_server *s)
{
    return s->outbox;
}

void puddle_server_stop(puddle_server *s)
{
    if (s)
        puddle_waker_wake(&s->stop);
}

void puddle_server_destroy(puddle_server *s)
{
    if (!s)
        return;
    puddle_sock_close(s->listener);
    puddle_waker_close(&s->stop);
    SSL_CTX_free(s->tls);
    puddle_replay_free(s->replay);
    puddle_roll_slot_free(s->roll_slot);
    puddle_pond_followers_stop(s->ctx.pond_followers); /* if it ran and was not stopped */
    puddle_pdm_stop(&s->ctx);
    puddle_levee_copy_stop(&s->ctx);
    puddle_levee_backup_stop(&s->ctx);
    puddle_levee_worker_stop(&s->ctx); /* before the Pools, which it asks who may call */
    puddle_pools_close(&s->ctx);       /* before the store and storage it keeps through */
    puddle_calls_stop(s->ctx.calls);
    puddle_ponds_close(s->ponds);
    puddle_transfers_close(s->transfers); /* stops its worker, which uses the streams and the files */
    puddle_outbox_close(s->outbox); /* stops its worker before what the worker uses goes away */
    puddle_streams_close(s->streams);
    puddle_devices_close(s->devices);
    puddle_people_close(s->people);
    puddle_files_close(s->files);
    puddle_groups_close(s->groups);
    puddle_bucket_free(s->anon_bucket);
    puddle_keyed_free(s->access_limit);
    puddle_assignments_close(s->assignments);
    puddle_identity_close(s->identity);
    puddle_auth_close(s->auth);
    puddle_profiles_close(s->profiles);
    puddle_store_close(s->store);
    puddle_conversations_close(s->conversations); /* after the store, which tells it of appends */
    puddle_storage *storage = s->storage;
    delete s;
    puddle_storage_close(storage); /* last: everything above kept what it keeps through it */
}

/* TLS as a connection for puddle_http_serve(). The socket's receive timeout makes a stalled read fail with
 * EAGAIN, which is reported as a timeout (< 0) rather than as the other side closing (0). */
static int ssl_read_cb(void *io, void *buf, size_t cap)
{
    SSL *ssl = (SSL *)io;
    errno = 0;
    int n = SSL_read(ssl, buf, (int)cap);
    if (n > 0)
        return n;
    int e = errno;
    if (SSL_get_error(ssl, n) == SSL_ERROR_ZERO_RETURN)
        return 0;
    return (e == EAGAIN || e == EWOULDBLOCK) ? -1 : 0;
}

static int ssl_write_cb(void *io, const void *buf, size_t len)
{
    SSL *ssl = (SSL *)io;
    const char *p = (const char *)buf;
    while (len) {
        int w = SSL_write(ssl, p, (int)len);
        if (w <= 0)
            return -1;
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

static int owner_check_cb(void *user, const char *authorization)
{
    return puddle_auth_check_bearer(((puddle_server *)user)->auth, authorization);
}

static size_t body_limit_cb(void *user, const puddle_request *req, int owner_ok)
{
    return puddle_router_body_limit(&((puddle_server *)user)->router, req, owner_ok);
}

static size_t route_big_cb(void *user, const puddle_request *req, int owner_ok, const unsigned char *body, size_t body_len, char *out,
                           size_t cap, int *status, puddle_big *big)
{
    return puddle_router_handle_big(&((puddle_server *)user)->router, req, owner_ok, body, body_len, out, cap, status, big);
}

static size_t route_cb(void *user, const puddle_request *req, int owner_ok, const unsigned char *body,
                       size_t body_len, char *out, size_t cap, int *status)
{
    return puddle_router_handle(&((puddle_server *)user)->router, req, owner_ok, body, body_len, out, cap, status);
}

static void handle_request(puddle_server *srv, SSL *ssl, const char *peer)
{
    puddle_http_handler h = { .owner_check = owner_check_cb, .body_limit = body_limit_cb, .route = route_cb, .route_big = route_big_cb,
                              .user = srv, .deadline_seconds = REQUEST_DEADLINE_SEC };
    puddle_io io = { .read = ssl_read_cb, .write = ssl_write_cb, .io = ssl };
    puddle_serve_info info;
    puddle_http_serve(&h, &io, &info);
    /* every request, for working out a problem (the client is told nothing, so this says why a 404 happened); one the Puddle
     * itself failed is worth more than that */
    if (info.status)
        puddle_log(info.status >= 500 ? PUDDLE_LOG_WARN : PUDDLE_LOG_DEBUG, "%s %s %s [%s] -> %d", peer, info.method, info.path,
                   info.auth, info.status);
}

/* A connection that never became TLS: what it was, at the level it deserves. Something speaking plain HTTP to a Puddle is a
 * mistake worth telling the owner (a proxy or probe set to http://), at most once a minute; the rest (a port check that
 * connects and closes, a scanner, a client that gave up) is detail. */
static void handshake_failed(const char *peer, const char *first, int n)
{
    static std::atomic<int64_t> last_plain{ 0 };
    static const char *const verbs[] = { "GET ", "POST ", "HEAD ", "PUT ", "OPTIONS ", "DELETE ", "PATCH ", "CONNECT " };
    bool plain = false;
    for (const char *v : verbs)
        plain = plain || (n >= (int)strlen(v) && !memcmp(first, v, strlen(v)));
    if (plain) {
        int64_t now = puddle_mono_ms(), was = last_plain.load();
        if (now - was >= 60 * 1000 && last_plain.compare_exchange_strong(was, now)) {
            puddle_log(PUDDLE_LOG_INFO,
                       "%s spoke plain HTTP to this Puddle, which only speaks HTTPS: a reverse proxy, load balancer or health "
                       "check pointed at it must use https:// (any certificate is fine)", peer);
            return;
        }
        puddle_log(PUDDLE_LOG_DEBUG, "%s spoke plain HTTP", peer);
    } else if (n == 0) {
        puddle_log(PUDDLE_LOG_DEBUG, "%s connected and closed without a word (a port check?)", peer);
    } else {
        puddle_log(PUDDLE_LOG_DEBUG, "%s TLS handshake failed", peer);
    }
}

static void *conn_main(void *arg)
{
    conn *c = (conn *)arg;
    puddle_server *s = c->srv;

    SSL *ssl = SSL_new(s->tls);
    char first[8];
    int peeked = puddle_sock_peek(c->sock, first, (int)sizeof first);
    if (peeked == 0 || (peeked > 0 && first[0] != 0x16)) { /* not a TLS handshake, which starts with 0x16 */
        handshake_failed(c->peer, first, peeked);
    } else if (ssl && SSL_set_fd(ssl, puddle_sock_fd(c->sock)) == 1) {
        if (SSL_accept(ssl) == 1) {
            handle_request(s, ssl, c->peer);
            SSL_shutdown(ssl);
            puddle_sock_finish(c->sock); /* so closing does not reset the connection under the answer */
        } else {
            handshake_failed(c->peer, first, peeked < 0 ? -1 : peeked);
        }
    }
    SSL_free(ssl);
    puddle_sock_close(c->sock);
    free(c);

    s->mu.lock();
    if (--s->active == 0)
        s->drained.notify_all();
    s->mu.unlock();
    return NULL;
}

int puddle_server_run(puddle_server *s)
{
    int rc = 0;
    int synced = puddle_sync_resume(&s->ctx);
    if (synced)
        puddle_log(PUDDLE_LOG_DEBUG, "queued %d update%s for the people we are connected to", synced, synced == 1 ? "" : "s");
    int resumed = puddle_flow_resume(&s->ctx);
    if (resumed)
        puddle_log(PUDDLE_LOG_DEBUG, "queued %d answer%s that were still owed", resumed, resumed == 1 ? "" : "s");
    puddle_group_reconcile(&s->ctx); /* connect to group members we are not yet connected to */
    if (puddle_outbox_start(s->outbox) != 0)
        puddle_log(PUDDLE_LOG_ERROR, "cannot start the outbox; nothing will be sent to other Puddles");
    s->ctx.pond_followers = puddle_pond_followers_start(&s->ctx);
    puddle_pdm_start(&s->ctx);
    puddle_pools_start(&s->ctx);
    puddle_levee_worker_start(&s->ctx, &s->router); /* attached to our Levee, if we are behind one */
    puddle_levee_backup_start(&s->ctx);             /* backups to the Levees that keep them */
    puddle_levee_copy_start(&s->ctx);               /* and the copy of the history there */
    /* copying from the owner's other devices (federation/own.h), once a minute, on a thread of its own */
    std::mutex own_mu;
    std::condition_variable own_cv;
    bool own_stop = false;
    std::thread own([&] {
        std::unique_lock<std::mutex> lk(own_mu);
        const char *every = getenv("PUDDLE_OWN_SYNC_MS"); /* for tests, which can't wait a minute */
        long ms = every ? atol(every) : 0;
        /* a device that was just added copies straight away, and tries again soon if the other isn't reached */
        while (!own_cv.wait_for(lk, std::chrono::milliseconds(ms > 0 ? ms : puddle_own_link_waiting(&s->ctx) ? 3000 : 60000),
                                [&] { return own_stop; })) {
            lk.unlock();
            puddle_own_tick(&s->ctx);
            lk.lock();
        }
    });
    {
        char cerr[200];
        s->ctx.calls = puddle_calls_start(&s->ctx, &s->fetch_hooks, cerr, sizeof cerr);
        if (!s->ctx.calls)
            puddle_log(PUDDLE_LOG_INFO, "no calls: %s", cerr);
    }

    for (;;) {
        puddle_sock socks[2] = { s->listener, s->stop.read_end };
        int which[2];
        int ready = puddle_sock_poll(socks, 2, 60 * 1000, which);
        if (ready == 0) { /* a quiet minute: look again for group members we asked and who never answered */
            puddle_group_reconcile(&s->ctx);
            continue;
        }
        if (ready < 0) {
            puddle_log(PUDDLE_LOG_CRITICAL, "stopping: waiting for connections failed: %s", strerror(errno));
            rc = -1;
            break;
        }
        if (which[1])
            break;
        if (which[0] == 2) {
            puddle_log(PUDDLE_LOG_CRITICAL, "stopping: the listening socket failed");
            rc = -1;
            break;
        }
        if (!which[0])
            continue;

        char peer[64];
        int out_of_fds;
        puddle_sock sock = puddle_sock_accept(s->listener, IO_TIMEOUT_SEC, peer, sizeof peer, &out_of_fds);
        if (sock == PUDDLE_SOCK_NONE) {
            if (out_of_fds) {
                puddle_log(PUDDLE_LOG_WARN, "accept: out of file descriptors");
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            }
            continue;
        }
        conn *c = (conn *)calloc(1, sizeof *c);
        if (!c) {
            puddle_sock_close(sock);
            continue;
        }
        c->srv = s;
        c->sock = sock;
        snprintf(c->peer, sizeof c->peer, "%s", peer);

        s->mu.lock();
        int busy = s->active >= MAX_CONNECTIONS;
        if (!busy)
            s->active++;
        s->mu.unlock();
        if (busy) {
            puddle_log(PUDDLE_LOG_WARN, "%s rejected: too many connections", c->peer);
            puddle_sock_close(sock);
            free(c);
            continue;
        }

        bool started = true;
        try {
            std::thread(conn_main, c).detach();
        } catch (const std::system_error &e) {
            started = false;
            puddle_log(PUDDLE_LOG_ERROR, "cannot start a connection thread: %s", e.what());
        }
        if (!started) {
            s->mu.lock();
            s->active--;
            s->mu.unlock();
            puddle_sock_close(sock);
            free(c);
        }
    }

    puddle_sock_close(s->listener);
    s->listener = PUDDLE_SOCK_NONE;

    /* in-flight connections are bounded by IO_TIMEOUT_SEC / REQUEST_DEADLINE_SEC */
    s->mu.lock();
    while (s->active > 0)
        wait_on(s->drained, s->mu);
    s->mu.unlock();
    puddle_pond_followers_stop(s->ctx.pond_followers); /* ends their requests that are waiting on the Ponds */
    s->ctx.pond_followers = NULL;
    puddle_pdm_stop(&s->ctx);
    puddle_pools_stop(&s->ctx);
    {
        std::lock_guard<std::mutex> g(own_mu);
        own_stop = true;
    }
    own_cv.notify_all();
    own.join();
    puddle_levee_copy_stop(&s->ctx);
    puddle_levee_backup_stop(&s->ctx);
    puddle_levee_worker_stop(&s->ctx);
    puddle_calls *calls = s->ctx.calls; /* a call going on ends, and the friend is told */
    s->ctx.calls = NULL;
    puddle_calls_stop(calls);

    puddle_log(PUDDLE_LOG_INFO, "stopped");
    return rc;
}
