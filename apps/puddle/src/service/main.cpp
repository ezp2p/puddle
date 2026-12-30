/* puddled: headless Puddle. Logs to stderr (journald / launchd). */
#include "core/levee.h"
#include "core/link.h"
#include "core/devsync.h"
#include "federation/own.h"
#include "federation/join.h"
#include "core/config.h"
#include "core/auth.h"
#include "core/backup.h"
#include "service/levee_backup.h"
#include "core/identity.h"
#include "core/keyring.h"
#include "core/phrase.h"
#include "base/json.h"
#include "base/log.h"
#include "http/client.h"
#include "platform/process.h"
#include "service/server.h"
#include "service/locked.h"
#include "service/unlock.h"
#include "storage/store.h"

#include <openssl/crypto.h>

#include <atomic>
#include <chrono>
#include <stdio.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>

static puddle_server *volatile g_server;
static std::atomic<bool> g_stop{ false };

static void on_stop(void)
{
    g_stop = true;
    if (g_server)
        puddle_server_stop(g_server); /* only wakes the server: safe in a signal handler */
}

/* --wait: no identity yet, and no terminal to make one in (a container, a service). Say how, then look again every couple
 * of seconds until `puddled --init` has made one and its phrase has been shown, and carry on. 0 when set up, -1 if told to
 * stop first. */
static int wait_for_setup(const puddle_config *cfg)
{
    puddle_on_stop_signal(on_stop);
    puddle_log(PUDDLE_LOG_INFO, "waiting to be set up: run `puddled --init` in a terminal where this Puddle runs. It makes the "
                                "identity and shows the recovery phrase; this Puddle starts by itself once that is done.");
    while (!g_stop) {
        if (puddle_identity_exists(cfg->data_dir) && !puddle_identity_unconfirmed(cfg->data_dir)) {
            puddle_log(PUDDLE_LOG_INFO, "set up; starting");
            return 0;
        }
        for (int i = 0; i < 10 && !g_stop; i++) /* two seconds, a little at a time, so a stop is quick */
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return -1;
}

static void usage(FILE *out)
{
    fprintf(out,
            "usage: puddled [-c|--config FILE] [--wait | --init | --roll | --pair | --accept DIGITS | --backup FILE |\n"
            "                --restore --from FILE | --levee | --join-levee LINK | --leave-levee |\n"
            "                --link-device LINK | --accept-own DIGITS | --address HOST[:PORT] |\n"
            "                --unlock | --unlock-methods | --passphrase | --add-secret | --forget KIND | --owner-token]\n"
            "\n"
            "  -c FILE  the config file (default: $PUDDLE_CONFIG, or ~/.config/puddle/puddle.yaml)\n"
            "  --wait   with no identity yet and no terminal, wait for `puddled --init` to be run (in a\n"
            "           container, say) and then start, instead of stopping\n"
            "  --init   make this Puddle's identity and show its recovery phrase, then exit\n"
            "           (a first run from a terminal does this by itself and carries on)\n"
            "  --roll   change your keys: asks for your current recovery phrase, gives you a new one, and\n"
            "           retires the old. The Puddle must not be running.\n"
            "  --pair   add a device while this Puddle runs: shows a pairing link to paste into it, waits for it,\n"
            "           and once its six digits match asks whether it is one of your Puddles or only uses this one\n"
            "  --accept DIGITS\n"
            "           accept the device that shows these six digits (when --pair couldn't ask: no terminal)\n"
            "  --backup FILE\n"
            "           write this whole Puddle (keys, friends, chats, files, phones, profiles) to FILE. Only\n"
            "           your recovery phrase opens it. It can be made while the Puddle runs; stop it first for\n"
            "           one that is exactly one moment.\n"
            "  --address HOST[:PORT]\n"
            "           set the public address friends reach this Puddle at (`advertise:` in puddle.yaml)\n"
            "  --link-device LINK|ADDRESS\n"
            "           make this computer another of your devices. LINK is a pairing link from your other Puddle\n"
            "           (`puddled --pair` there, or the app), which then has to allow it. After --restore, give its\n"
            "           ADDRESS instead. That Puddle has to be behind a Levee. Run with puddled stopped.\n"
            "  --accept-own DIGITS\n"
            "           allow the device that shows these six digits to be one of your own Puddles: it is given\n"
            "           your identity\n"
            "  --restore --from FILE\n"
            "           bring your Puddle back here, asking for your recovery phrase. FILE is a backup (from\n"
            "           --backup, or Puddle's Settings), which brings back everything; the levee:// link of a\n"
            "           Levee that keeps your backups (all you need besides your phrase); or a copy of your chain\n"
            "           (identity/chain.jsonl, not secret), which brings back only your identity, and needs your\n"
            "           LATEST phrase. (--chain FILE is the same as --from FILE.)\n"
            "  --levee  whether this Puddle is behind a Levee (docs/levee.md): its address, and whether it is\n"
            "           connected to it now\n"
            "  --join-levee LINK\n"
            "           put this Puddle behind the Levee a levee:// link names (from `leveectl join` on the\n"
            "           Levee): friends reach it there from then on, and it needs no open ports. Quote the link.\n"
            "  --leave-levee\n"
            "           take it out again: friends are told its own address, and the Levee deletes what it kept\n"
            "\n"
            "Everything in the data folder is encrypted. A Puddle unlocks with its container secret (unlock_secret_file in\n"
            "puddle.yaml, or PUDDLE_UNLOCK_SECRET_FILE), or the system's keychain, or else asks for its passphrase in the\n"
            "terminal. With none of those it waits, locked, for a phone or --unlock. Your recovery phrase always unlocks it too.\n"
            "  --unlock unlock the locked Puddle running here: asks for its passphrase (or your recovery phrase)\n"
            "  --unlock-methods\n"
            "           the ways this Puddle unlocks\n"
            "  --passphrase\n"
            "           set or change the passphrase\n"
            "  --add-secret\n"
            "           let the container secret named in the config unlock it (a Docker or Kubernetes secret)\n"
            "  --forget KIND\n"
            "           take a way to unlock away: passphrase, secret or keychain\n"
            "  --owner-token\n"
            "           print the owner token (for scripts that use the owner API here; keep it secret)\n");
}

/* The phrase goes to the terminal and nowhere else: never to the log, which a service manager keeps. */
static void show_phrase(const char *phrase, int interactive)
{
    printf("\n"
           "This Puddle has no identity yet, so one has been made.\n"
           "\n"
           "  RECOVERY PHRASE (shown once, and not stored anywhere)\n"
           "\n"
           "      %s\n"
           "\n"
           "Write it down now, on paper or in a password manager. It is the only way to get your\n"
           "identity back if this computer is lost, and anyone who has it can take your identity.\n"
           "Each time you change your keys you will get a new phrase, and the old one stops working.\n"
           "\n",
           phrase);
    fflush(stdout);
    if (interactive) {
        printf("Press Enter once you have written it down. ");
        fflush(stdout);
        char line[64];
        if (!fgets(line, sizeof line, stdin)) {
            /* stdin closed: carry on, the phrase has been shown */
        }
        printf("\n");
    }
}

/* Read a line from the terminal without showing it. */
static int read_secret(const char *prompt, char *out, size_t cap)
{
    printf("%s", prompt);
    fflush(stdout);
    int quiet = puddle_console_echo(0);
    char *got = fgets(out, (int)cap, stdin);
    if (quiet)
        puddle_console_echo(1);
    printf("\n");
    if (!got)
        return -1;
    out[strcspn(out, "\r\n")] = '\0';
    return 0;
}

/* ---- unlocking the data folder (service/unlock.h, core/keyring.h) ---- */

/* Unlock it for this process: quietly (a container secret, the system's keychain), else by asking for the passphrase in a
 * terminal. 0 unlocked; 1 locked and no terminal to ask in; 2 no keyring yet (an install from before encryption: nothing to
 * unlock); -1 failed, said why. */
static int unlock_here(const puddle_config *cfg)
{
    char err[512];
    unsigned char hk[32];
    puddle_unlock_result r = puddle_unlock_start(cfg, hk, err, sizeof err);
    OPENSSL_cleanse(hk, sizeof hk); /* remembered for the process; not needed here */
    if (r == PUDDLE_UNLOCKED)
        return 0;
    if (r == PUDDLE_UNLOCK_NO_KEYRING)
        return 2;
    if (r == PUDDLE_UNLOCK_FAILED) {
        fprintf(stderr, "puddled: %s\n", err);
        return -1;
    }
    if (!puddle_console_interactive())
        return 1;
    for (int tries = 0; tries < 3; tries++) {
        char pass[512];
        if (read_secret("Passphrase to unlock this Puddle (or your recovery phrase): ", pass, sizeof pass) != 0)
            return -1;
        int rc = puddle_unlock_typed(cfg, pass, hk, NULL, err, sizeof err);
        OPENSSL_cleanse(pass, sizeof pass);
        OPENSSL_cleanse(hk, sizeof hk);
        if (rc == 0)
            return 0;
        fprintf(stderr, "%s\n", err);
    }
    return -1;
}

/* For a command that needs the data folder unlocked: 0, or 1 having said why not. */
static int need_unlocked(const puddle_config *cfg)
{
    int r = unlock_here(cfg);
    if (r == 1)
        fprintf(stderr, "puddled: this Puddle is locked, and there is no terminal to ask for its passphrase in (or give it a "
                        "container secret: unlock_secret_file in puddle.yaml).\n");
    return r == 0 || r == 2 ? 0 : 1;
}

/* A new passphrase, typed twice. 0, or -1. */
static int new_passphrase(char *out, size_t cap)
{
    for (;;) {
        char again[512];
        if (read_secret("A passphrase to unlock this Puddle with (at least 8 characters): ", out, cap) != 0)
            return -1;
        if (strlen(out) < PUDDLE_PASSPHRASE_MIN) {
            fprintf(stderr, "That's too short.\n");
            continue;
        }
        if (read_secret("The same again: ", again, sizeof again) != 0)
            return -1;
        int same = strcmp(out, again) == 0;
        OPENSSL_cleanse(again, sizeof again);
        if (same)
            return 0;
        fprintf(stderr, "They're not the same; again.\n");
    }
}

/* No keyring yet (a new identity, or one from before encryption): make one. The container secret if the config names one;
 * otherwise, in a terminal, a passphrase. 0 set up; 1 can't be now (no terminal, no secret), said why; -1 failed. */
static int setup_here(const puddle_config *cfg)
{
    char err[512], pass[512] = "";
    unsigned char hk[32];
    int has_secret = *puddle_config_secret_file(cfg) != '\0';
    if (!has_secret) {
        if (!puddle_console_interactive()) {
            fprintf(stderr, "puddled: the data folder isn't encrypted yet, and there is nothing to unlock it with: run puddled in a "
                            "terminal once to choose a passphrase, or give it a container secret (unlock_secret_file in "
                            "puddle.yaml).\n");
            return 1;
        }
        printf("\nEverything this Puddle keeps is encrypted. Choose a passphrase to unlock it with when it starts.\n"
               "If you forget it, your recovery phrase unlocks it too.\n\n");
        if (new_passphrase(pass, sizeof pass) != 0)
            return -1;
    }
    int rc = puddle_unlock_setup(cfg, has_secret ? NULL : pass, 0, hk, err, sizeof err);
    OPENSSL_cleanse(pass, sizeof pass);
    OPENSSL_cleanse(hk, sizeof hk);
    if (rc != 0) {
        fprintf(stderr, "puddled: %s\n", err);
        return -1;
    }
    printf("Encrypted. It unlocks with %s.\n", has_secret ? "its container secret" : "your passphrase");
    return 0;
}

/* Locked, and nobody to ask: wait for a phone the owner lets unlock it, or `puddled --unlock` (service/locked.h), or a stop. 0
 * unlocked, 1 stopped. */
static int wait_locked(const puddle_config *cfg)
{
    char err[512] = "";
    unsigned char hk[32];
    puddle_on_stop_signal(on_stop);
    puddle_log(PUDDLE_LOG_WARN, "locked: this Puddle's data is encrypted and nothing here could unlock it. Unlock it from a phone that "
                                "may, run `puddled --unlock` here, or start it in a terminal to type its passphrase. (A container "
                                "secret lets it start by itself: unlock_secret_file in puddle.yaml, or PUDDLE_UNLOCK_SECRET_FILE.)");
    int rc = puddle_locked_serve(cfg, [] { return g_stop ? 1 : 0; }, hk, err, sizeof err);
    OPENSSL_cleanse(hk, sizeof hk); /* remembered for the process */
    if (rc == 0) {
        puddle_log(PUDDLE_LOG_INFO, "unlocked");
        return 0;
    }
    if (rc < 0) {
        puddle_log(PUDDLE_LOG_WARN, "%s. Waiting, locked.", err);
        while (!g_stop)
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return 1;
}

/* --unlock: open the locked Puddle running here. The passphrase (or recovery phrase) is turned into a key in this process, and
 * only that key is sent, sealed to the one the Puddle made at this start. */
static int unlock_running(const puddle_config *cfg)
{
    char err[512] = "", typed[512] = "", target[100], body[600], why[200];
    unsigned char kw[32];
    const char *kind = "passphrase";
    char *chain = NULL;
    size_t cl = 0;
    puddle_chain_head head;
    puddle_unlock_offer offer;
    puddle_net_reply r;
    int rc = 1;
    puddle_storage *st = puddle_storage_open_files(cfg->data_dir, err, sizeof err);
    if (!st || puddle_blob_get(st, "identity/chain.jsonl", 0, &chain, &cl) != 0 ||
        puddle_chain_verify(chain, cl, NULL, &head, why, sizeof why) != 0) {
        fprintf(stderr, "puddled: there is no identity to unlock in %s.\n", cfg->data_dir);
        free(chain);
        puddle_storage_close(st);
        return 1;
    }
    free(chain);
    snprintf(target, sizeof target, "/unlock/v1?id=%s", head.id);
    puddle_open_request(cfg, "GET", target, NULL, &r);
    if (r.result != PUDDLE_NET_OK)
        fprintf(stderr, "puddled: %s\n", r.reason);
    else if (r.status != 200 || !r.body)
        fprintf(stderr, "puddled: this Puddle isn't waiting to be unlocked.\n");
    else if (puddle_unlock_offer_read(r.body, r.body_len, head.id, &offer) != 0)
        fprintf(stderr, "puddled: what answered couldn't prove it is this Puddle, so nothing was sent to it.\n");
    else
        rc = 0;
    puddle_net_reply_free(&r);
    if (rc == 0) {
        rc = 1;
        if (read_secret("Passphrase to unlock this Puddle (or your recovery phrase): ", typed, sizeof typed) == 0) {
            int k;
            if (puddle_phrase_parse(typed, NULL) == PUDDLE_PHRASE_OK) { /* opens the history key itself */
                unsigned char sk[32], pk[32];
                kind = "history";
                k = puddle_identity_phrase_enc(typed, sk, pk, err, sizeof err) == 0 ? puddle_keyring_open_identity(st, sk, kw, err, sizeof err) : -1;
                OPENSSL_cleanse(sk, sizeof sk);
            } else {
                k = puddle_keyring_passphrase_key(st, typed, kw);
                if (k == 1)
                    snprintf(err, sizeof err, "this Puddle has no passphrase to unlock with: type your recovery phrase");
                else if (k != 0)
                    snprintf(err, sizeof err, "the keyring is damaged");
            }
            if (k != 0)
                fprintf(stderr, "puddled: %s\n", err);
            else if (puddle_unlock_body(&offer, kind, kw, body, sizeof body)) {
                puddle_open_request(cfg, "POST", target, body, &r);
                if (r.result != PUDDLE_NET_OK)
                    fprintf(stderr, "puddled: %s\n", r.reason);
                else if (r.status == 204)
                    printf("Unlocked.\n"), rc = 0;
                else
                    fprintf(stderr, "puddled: that didn't unlock it.\n");
                puddle_net_reply_free(&r);
            }
        }
    }
    OPENSSL_cleanse(typed, sizeof typed);
    OPENSSL_cleanse(kw, sizeof kw);
    puddle_storage_close(st);
    return rc;
}

/* The ways in there are, and changing them: --unlock-methods, --passphrase, --add-secret, --forget KIND. */
static int unlock_methods(const puddle_config *cfg, const char *change)
{
    char err[512], kinds[256];
    if (need_unlocked(cfg) != 0)
        return 1;
    puddle_storage *st = puddle_storage_open_files(cfg->data_dir, err, sizeof err);
    if (!st) {
        fprintf(stderr, "puddled: %s\n", err);
        return 1;
    }
    int rc = 1;
    unsigned char hk[32];
    if (!puddle_keyring_exists(st)) {
        puddle_storage_close(st);
        return setup_here(cfg) == 0 ? 0 : 1;
    }
    if (puddle_storage_history_key(st, hk) != 0) {
        fprintf(stderr, "puddled: it isn't unlocked.\n");
        goto out;
    }
    if (!strcmp(change, "list")) {
        rc = 0;
    } else if (!strcmp(change, "passphrase")) {
        char pass[512];
        if (!puddle_console_interactive()) {
            fprintf(stderr, "puddled: --passphrase needs a terminal.\n");
            goto out;
        }
        rc = new_passphrase(pass, sizeof pass) == 0 && puddle_keyring_set_passphrase(st, hk, pass, 0, err, sizeof err) == 0 ? 0 : 1;
        OPENSSL_cleanse(pass, sizeof pass);
    } else if (!strcmp(change, "secret")) {
        const char *file = puddle_config_secret_file(cfg);
        if (!*file) {
            fprintf(stderr, "puddled: say where the secret is first: unlock_secret_file in puddle.yaml, or PUDDLE_UNLOCK_SECRET_FILE.\n");
            goto out;
        }
        FILE *f = fopen(file, "rb");
        char secret[4096];
        size_t n = f ? fread(secret, 1, sizeof secret, f) : 0;
        if (f)
            fclose(f);
        while (n && (secret[n - 1] == '\n' || secret[n - 1] == '\r'))
            n--;
        if (!f || n == sizeof secret) {
            fprintf(stderr, "puddled: cannot read %s\n", file);
            goto out;
        }
        rc = puddle_keyring_set_secret(st, hk, secret, n, err, sizeof err) == 0 ? 0 : 1;
        OPENSSL_cleanse(secret, sizeof secret);
    } else {
        int r = puddle_keyring_remove(st, change, err, sizeof err);
        if (r == 1)
            snprintf(err, sizeof err, "there is no way in of the kind \"%s\"", change);
        rc = r == 0 ? 0 : 1;
    }
    if (rc != 0 && err[0])
        fprintf(stderr, "puddled: %s\n", err);
    if (puddle_keyring_kinds(st, kinds, sizeof kinds) == 0)
        printf("This Puddle unlocks with: %s\n(identity: your recovery phrase, always.)\n", kinds);
out:
    OPENSSL_cleanse(hk, sizeof hk);
    puddle_storage_close(st);
    return rc;
}

/* Change the keys. Two steps, so that quitting part way costs nothing: the old phrase keeps working until
 * the new one has been written down. */
static int roll_keys(const puddle_config *cfg)
{
    char err[512];
    if (!puddle_console_interactive()) {
        fprintf(stderr, "puddled: --roll needs a terminal: it asks for your recovery phrase and shows a new one.\n");
        return 1;
    }
    /* the data directory's lock, so that no running Puddle is holding the old keys in memory */
    puddle_store *lock = puddle_store_open(cfg->data_dir, err, sizeof err);
    if (!lock) {
        fprintf(stderr, "puddled: %s\n(Stop the running Puddle first; it would keep using the old keys.)\n", err);
        return 1;
    }
    if (need_unlocked(cfg) != 0) {
        puddle_store_close(lock);
        return 1;
    }
    puddle_identity *id = puddle_identity_open(cfg->data_dir, err, sizeof err);
    if (!id) {
        fprintf(stderr, "puddled: %s\n", err);
        puddle_store_close(lock);
        return 1;
    }

    int rc = 1;
    char current[128], fresh[PUDDLE_PHRASE_LEN + 1];
    printf("Changing your keys. Nothing changes until you confirm the new phrase has been written down.\n\n");
    if (read_secret("Your CURRENT recovery phrase: ", current, sizeof current) != 0) {
        fprintf(stderr, "puddled: no phrase given.\n");
        goto done;
    }
    puddle_roll *roll; roll = puddle_identity_roll_prepare(id, current, fresh, err, sizeof err);
    memset(current, 0, sizeof current);
    if (!roll) {
        fprintf(stderr, "puddled: %s\n", err);
        goto done;
    }
    printf("\n  NEW RECOVERY PHRASE (shown once, and not stored anywhere)\n\n      %s\n\n"
           "Write it down now. The moment you continue, your OLD phrase stops working, so the new one is\n"
           "the only way back to your identity. To keep the old keys instead, press Ctrl-C now.\n\n"
           "Press Enter once the new phrase is written down. ", fresh);
    fflush(stdout);
    char line[16];
    if (!fgets(line, sizeof line, stdin)) {
        printf("\nNo confirmation, so nothing has changed.\n");
        puddle_roll_abandon(roll);
        goto done;
    }
    printf("\n");
    if (puddle_identity_roll_commit(id, roll, err, sizeof err) != 0) {
        fprintf(stderr, "puddled: %s\n", err);
        puddle_roll_abandon(roll);
        goto done;
    }
    printf("Done. Your keys have changed and your new phrase is the one that counts.\n"
           "Your user id is the same, so nobody needs to add you again.\n");
    rc = 0;
done:
    memset(fresh, 0, sizeof fresh);
    puddle_identity_close(id);
    puddle_store_close(lock);
    return rc;
}

/* ---- devices, through the running Puddle's owner API (api/openapi.yaml, "devices") ---- */

/* the devices the Puddle lists: id, name, state, check */
struct listed_device {
    char id[64], name[80], state[16], check[8];
};

static int list_devices(const puddle_config *cfg, std::vector<listed_device> &out, char *why, size_t whylen)
{
    puddle_net_reply r;
    puddle_owner_request(cfg, "GET", "/api/v1/devices", NULL, &r);
    int rc = -1;
    puddle_span arr, item;
    if (r.result != PUDDLE_NET_OK)
        snprintf(why, whylen, "%s", r.reason);
    else if (r.status != 200 || !r.body || puddle_json_member(r.body, r.body_len, "devices", &arr) != 0)
        snprintf(why, whylen, "the Puddle answered %d", r.status);
    else {
        out.clear();
        size_t cur = 0;
        while (puddle_json_array_next(arr, &cur, &item) == 1) {
            listed_device d;
            memset(&d, 0, sizeof d);
            puddle_span v;
            if (puddle_json_member(item.p, item.len, "id", &v) == 0)
                puddle_json_string(v, d.id, sizeof d.id);
            if (puddle_json_member(item.p, item.len, "name", &v) == 0)
                puddle_json_string(v, d.name, sizeof d.name);
            if (puddle_json_member(item.p, item.len, "state", &v) == 0)
                puddle_json_string(v, d.state, sizeof d.state);
            if (puddle_json_member(item.p, item.len, "check", &v) == 0)
                puddle_json_string(v, d.check, sizeof d.check);
            out.push_back(d);
        }
        rc = 0;
    }
    puddle_net_reply_free(&r);
    return rc;
}

static int device_verb(const puddle_config *cfg, const char *id, const char *verb, const char *body = "{}")
{
    char target[160];
    snprintf(target, sizeof target, "/api/v1/devices/%s/%s", id, verb);
    puddle_net_reply r;
    puddle_owner_request(cfg, "POST", target, body, &r);
    int ok = r.result == PUDDLE_NET_OK && r.status / 100 == 2;
    if (!ok)
        fprintf(stderr, "puddled: %s\n", r.result != PUDDLE_NET_OK ? r.reason : r.body ? r.body : "it was refused");
    puddle_net_reply_free(&r);
    return ok ? 0 : 1;
}

static void show_check(const char *check, char out[8])
{
    snprintf(out, 8, "%.3s %.3s", check, strlen(check) > 3 ? check + 3 : "");
}

/* Make a pairing link, wait for the device it lets in, and accept it once the owner says the digits match. */
static int pair_device(const puddle_config *cfg)
{
    char why[256];
    std::vector<listed_device> before, now;
    if (list_devices(cfg, before, why, sizeof why) != 0) {
        fprintf(stderr, "puddled: %s\n", why);
        return 1;
    }
    puddle_net_reply r;
    puddle_owner_request(cfg, "POST", "/api/v1/devices/pair", "{}", &r);
    char link[1024] = "";
    puddle_span v;
    if (r.result != PUDDLE_NET_OK) {
        fprintf(stderr, "puddled: %s\n", r.reason);
    } else if (r.status == 409 && r.body && strstr(r.body, "no_address")) {
        fprintf(stderr, "puddled: this Puddle doesn't know the address it is reached at, so a device couldn't find it. Set\n"
                        "`advertise: \"host:port\"` in %s/puddle.yaml (where your phone or app reaches it), and restart it.\n",
                cfg->dir);
    } else if (r.status / 100 != 2 || !r.body || puddle_json_member(r.body, r.body_len, "link", &v) != 0 ||
               puddle_json_string(v, link, sizeof link) != 0) {
        fprintf(stderr, "puddled: the Puddle answered %d: %s\n", r.status, r.body ? r.body : "");
    }
    puddle_net_reply_free(&r);
    if (!link[0])
        return 1;
    printf("\nPaste this into the new device. On a computer that should be a Puddle of its own, choose \"Add this to my\n"
           "Puddle\"; to only use this one, \"Connect to my Puddle\". It works once, for ten minutes:\n\n    %s\n\n", link);
    if (!puddle_console_interactive()) {
        printf("Then, with the six digits the device shows:\n"
               "    puddled --accept-own DIGITS   one of your Puddles: it gets your identity and a copy of everything\n"
               "    puddled --accept DIGITS       a phone or app that only uses this Puddle\n");
        return 0;
    }
    printf("Waiting for it... (Ctrl-C to stop; `puddled --accept-own DIGITS` or `--accept DIGITS` accepts it later)\n");
    fflush(stdout);
    for (int waited = 0; waited < 10 * 60; waited += 2) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        if (list_devices(cfg, now, why, sizeof why) != 0)
            continue;
        for (const listed_device &d : now) {
            bool seen = false;
            for (const listed_device &b : before)
                seen = seen || !strcmp(b.id, d.id);
            if (seen || strcmp(d.state, "pending") != 0)
                continue;
            char shown[8];
            show_check(d.check, shown);
            printf("\n\"%s\" wants to use this Puddle. It should show:  %s\n\n"
                   "Only if it shows the same number, accept it:\n"
                   "  1  as one of your Puddles: it gets your identity and a copy of everything\n"
                   "  2  as a phone or app that only uses this Puddle\n"
                   "Anything else declines it.\n",
                   d.name, shown);
            for (;;) {
                printf("[1/2/N] ");
                fflush(stdout);
                char answer[16] = "";
                if (!fgets(answer, sizeof answer, stdin) || (answer[0] != '1' && answer[0] != '2')) {
                    device_verb(cfg, d.id, "decline");
                    printf("Declined.\n");
                    return 1;
                }
                if (answer[0] == '2') {
                    if (device_verb(cfg, d.id, "accept") != 0)
                        return 1;
                    printf("Accepted. \"%s\" uses this Puddle now.\n", d.name);
                    return 0;
                }
                puddle_net_reply r2;
                char target[160];
                snprintf(target, sizeof target, "/api/v1/devices/%s/accept", d.id);
                puddle_owner_request(cfg, "POST", target, "{\"own\":true}", &r2);
                const bool ok = r2.result == PUDDLE_NET_OK && r2.status / 100 == 2;
                const bool levee = r2.status == 409 && r2.body && strstr(r2.body, "needs_levee");
                if (!ok && !levee)
                    fprintf(stderr, "puddled: %s\n", r2.result != PUDDLE_NET_OK ? r2.reason : r2.body ? r2.body : "it was refused");
                puddle_net_reply_free(&r2);
                if (ok) {
                    printf("Allowed. \"%s\" is now being given your identity.\n", d.name);
                    return 0;
                }
                if (!levee)
                    return 1;
                printf("More than one Puddle of yours needs a Levee, and this one isn't behind one yet. Join one first\n"
                       "(`puddled --join-levee 'levee://…'`), then run `puddled --pair` again. Or choose 2.\n");
            }
        }
    }
    printf("Nothing used the link in ten minutes, so it has expired. Run `puddled --pair` again for a new one.\n");
    return 1;
}

/* Accept the pending device that shows `digits`. */
static int accept_by_check(const puddle_config *cfg, const char *digits, int own)
{
    char want[8] = "", why[256];
    size_t n = 0;
    for (const char *p = digits; *p && n < 7; p++)
        if (*p >= '0' && *p <= '9')
            want[n++] = *p;
    want[n] = '\0';
    if (n != 6) {
        fprintf(stderr, "puddled: --accept takes the six digits the device shows\n");
        return 2;
    }
    std::vector<listed_device> all;
    if (list_devices(cfg, all, why, sizeof why) != 0) {
        fprintf(stderr, "puddled: %s\n", why);
        return 1;
    }
    for (const listed_device &d : all)
        if (!strcmp(d.state, "pending") && !strcmp(d.check, want)) {
            if (device_verb(cfg, d.id, "accept", own ? "{\"own\":true}" : "{}") != 0)
                return 1;
            printf(own ? "Allowed. \"%s\" is now being given your identity.\n" : "Accepted. \"%s\" uses this Puddle now.\n", d.name);
            return 0;
        }
    fprintf(stderr, "puddled: no device waiting to be let in shows %s.\n", want);
    return 1;
}

/* ---- the Levee, through the running Puddle's owner API (api/openapi.yaml, "Levee") ---- */

/* GET /api/v1/levee's answer, said for a person. 0, or 1 with why on stderr. */
static int say_levee(const char *json, size_t len)
{
    puddle_span v;
    char address[300] = "", id[64] = "";
    auto flag = [&](const char *key) {
        return puddle_json_member(json, len, key, &v) == 0 && v.len == 4 && !memcmp(v.p, "true", 4);
    };
    if (!puddle_json_valid_object(json, len)) {
        fprintf(stderr, "puddled: the Puddle's answer can't be read\n");
        return 1;
    }
    if (!flag("joined")) {
        printf("This Puddle is not behind a Levee: friends reach it at its own address.\n"
               "On your Levee, run `leveectl join`, then here: puddled --join-levee 'levee://…'\n");
        return 0;
    }
    if (puddle_json_member(json, len, "address", &v) == 0)
        puddle_json_string(v, address, sizeof address);
    if (puddle_json_member(json, len, "id", &v) == 0)
        puddle_json_string(v, id, sizeof id);
    printf("Behind the Levee at %s (id %.12s…).\n", address, id);
    printf("  Connected:  %s\n", flag("attached") ? "yes" : "not now (trying again; what friends send waits there)");
    printf("  Calls:      %s\n", !flag("calls") ? "no relay on this Levee" : "through its relay");
    if (flag("calls"))
        printf("  Pond voice: %s\n", flag("pond_voice_direct") ? "straight to the Pond (Ponds see this Puddle's address)" : "through the relay");
    return 0;
}

static int levee_show(const puddle_config *cfg)
{
    puddle_net_reply r;
    puddle_owner_request(cfg, "GET", "/api/v1/levee", NULL, &r);
    int rc;
    if (r.result != PUDDLE_NET_OK) {
        fprintf(stderr, "puddled: %s\n", r.reason);
        rc = 1;
    } else if (r.status == 404) {
        fprintf(stderr, "puddled: this Puddle doesn't know about Levees: it is older than this puddled. Update it and restart it.\n");
        rc = 1;
    } else if (r.status != 200 || !r.body) {
        fprintf(stderr, "puddled: the Puddle answered %d\n", r.status);
        rc = 1;
    } else {
        rc = say_levee(r.body, r.body_len);
    }
    puddle_net_reply_free(&r);
    return rc;
}

static int levee_join(const puddle_config *cfg, const char *link)
{
    while (*link == ' ' || *link == '\t')
        link++;
    puddle_levee_link parsed;
    if (puddle_levee_link_parse(link, &parsed) != 0) {
        fprintf(stderr, "puddled: that isn't a Levee's join link (levee://…). On the Levee, run: leveectl join\n");
        return 2;
    }
    char body[1200];
    puddle_jw w;
    puddle_jw_init(&w, body, sizeof body);
    puddle_jw_object(&w);
    puddle_jw_str(&w, "link", link);
    puddle_jw_end_object(&w);
    if (!puddle_jw_finish(&w)) {
        fprintf(stderr, "puddled: that link is too long to be a Levee's\n");
        return 2;
    }
    printf("Joining the Levee...\n");
    fflush(stdout);
    puddle_net_reply r;
    puddle_owner_request(cfg, "POST", "/api/v1/levee/join", body, &r);
    int rc = 1;
    puddle_span v;
    char message[300] = "";
    if (r.result != PUDDLE_NET_OK) {
        fprintf(stderr, "puddled: %s\n", r.reason);
    } else if (r.status == 200 && r.body) {
        printf("Joined. Friends are told your new address now.\n\n");
        puddle_net_reply_free(&r);
        /* the Puddle connects to it by itself, in a moment: wait for that, so what we say is how it is */
        for (int i = 0; i < 20; i++) {
            puddle_owner_request(cfg, "GET", "/api/v1/levee", NULL, &r);
            puddle_span a;
            bool attached = r.result == PUDDLE_NET_OK && r.status == 200 && r.body &&
                            puddle_json_member(r.body, r.body_len, "attached", &a) == 0 && a.len == 4 && !memcmp(a.p, "true", 4);
            if (attached || i == 19)
                break;
            puddle_net_reply_free(&r);
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        rc = r.result == PUDDLE_NET_OK && r.status == 200 && r.body ? say_levee(r.body, r.body_len) : 0;
    } else if (r.status == 404) {
        fprintf(stderr, "puddled: this Puddle doesn't know about Levees: it is older than this puddled. Update it and restart it.\n");
    } else {
        if (r.body && puddle_json_member(r.body, r.body_len, "message", &v) == 0)
            puddle_json_string(v, message, sizeof message);
        fprintf(stderr, "puddled: the Levee couldn't be joined%s%s\n", message[0] ? ": " : "", message);
    }
    puddle_net_reply_free(&r);
    return rc;
}

static int levee_leave(const puddle_config *cfg)
{
    if (puddle_console_interactive()) {
        printf("Leave the Levee? Friends are told this Puddle's own address instead, and it needs an open port again to be\n"
               "reached. What the Levee was keeping for you is deleted there. [y/N] ");
        fflush(stdout);
        char answer[16] = "";
        if (!fgets(answer, sizeof answer, stdin) || (answer[0] != 'y' && answer[0] != 'Y')) {
            printf("Still behind the Levee.\n");
            return 1;
        }
    }
    puddle_net_reply r;
    puddle_owner_request(cfg, "POST", "/api/v1/levee/leave", "{}", &r);
    int rc = 1;
    if (r.result != PUDDLE_NET_OK)
        fprintf(stderr, "puddled: %s\n", r.reason);
    else if (r.status == 204)
        printf("Left the Levee. Friends are told this Puddle's own address.\n"), rc = 0;
    else
        fprintf(stderr, "puddled: the Puddle answered %d\n", r.status);
    puddle_net_reply_free(&r);
    return rc;
}

/* The public address, asked for at first setup: friends can't be told where to find us without it, and working it out by
 * ourselves isn't reliable behind a router. 0 set (or a Levee will be joined), -1 given up (no more input). */
static int ask_address(puddle_config *cfg)
{
    char where[PUDDLE_ADDR_MAX], line[256], err[256];
    if (puddle_needs_levee(cfg)) {
        printf("\nThis device can't be reached by itself, so it needs a Levee: join one with `puddled --join-levee LINK`\n"
               "while it runs.\n");
        return 0;
    }
    if (puddle_my_address(cfg, where, sizeof where))
        return 0;
    for (;;) {
        printf("\nWhat is this Puddle's public address? Friends connect to it: your IP address or host name, as they reach it\n"
               "from outside, with \":port\" if it isn't %u. If you're going to use a Levee instead, type levee.\n> ", cfg->port);
        fflush(stdout);
        if (!fgets(line, sizeof line, stdin))
            return -1;
        line[strcspn(line, "\r\n")] = '\0';
        if (!strcmp(line, "levee")) {
            printf("Join it with `puddled --join-levee LINK` once this Puddle runs.\n");
            return 0;
        }
        if (!line[0])
            continue;
        if (puddle_config_set_advertise(cfg, line, err, sizeof err) == 0) {
            printf("Saved: friends reach you at %s.\n", cfg->advertise);
            return 0;
        }
        printf("%s\n", err);
    }
}

/* Make this computer another of the owner's devices: `address` is where their other Puddle (or its Levee) is reached. */
/* With a pairing link: ask, show the six digits, and wait to be allowed. The identity is then here; the address to copy
 * from goes to `address`. */
static int join_as_own(const puddle_config *cfg, const char *link, std::string &address)
{
    char err[512], check[7], shown[8], name[65] = "another computer";
    puddle_join *j = puddle_join_start(link, name, check, err, sizeof err);
    if (!j) {
        fprintf(stderr, "puddled: %s\n", err);
        return -1;
    }
    show_check(check, shown);
    printf("On your other Puddle, allow the device that shows  %s  as one of your own\n"
           "(in the app, or `puddled --accept-own %s` there). Waiting...\n",
           shown, check);
    fflush(stdout);
    int rc = 0;
    for (int i = 0; i < 300 && rc == 0; i++) {
        std::this_thread::sleep_for(std::chrono::seconds(2));
        rc = puddle_join_poll(j, cfg->data_dir, err, sizeof err);
    }
    if (rc == 1)
        address = puddle_join_address(j);
    else
        fprintf(stderr, "puddled: %s\n", rc < 0 ? err : "nobody allowed it in time");
    puddle_join_free(j);
    return rc == 1 ? 0 : -1;
}

static int link_device(const puddle_config *cfg, const char *address)
{
    char err[512];
    std::string from;
    if (need_unlocked(cfg) != 0)
        return 1;
    if (!strncmp(address, "puddle-pair://", 14)) {
        if (puddle_identity_exists(cfg->data_dir)) {
            fprintf(stderr, "puddled: this Puddle has an identity already; give it your other Puddle's address instead\n");
            return 1;
        }
        if (join_as_own(cfg, address, from) != 0)
            return 1;
        address = from.c_str();
    }
    if (!puddle_identity_exists(cfg->data_dir)) {
        fprintf(stderr, "puddled: this Puddle has no identity yet. A device of yours has the same one: bring it here first with\n"
                        "`puddled --restore --from FILE` (your recovery phrase, and your other Puddle's identity/chain.jsonl).\n");
        return 1;
    }
    puddle_store *store = puddle_store_open(cfg->data_dir, err, sizeof err); /* holds the folder: nobody else is running on it */
    puddle_storage *storage = store ? puddle_storage_open_files(cfg->data_dir, err, sizeof err) : NULL;
    puddle_identity *id = storage ? puddle_identity_open(cfg->data_dir, err, sizeof err) : NULL;
    int rc = 1;
    puddle_ctx ctx = {};
    ctx.config = cfg;
    ctx.storage = storage;
    ctx.identity = id;
    ctx.store = store;
    ctx.streams = id ? puddle_streams_open_with(storage, err, sizeof err) : NULL;
    if (!ctx.streams) {
        fprintf(stderr, "puddled: %s\n", err);
    } else if (puddle_own_device_id(storage, ctx.device_id) != 0) {
        fprintf(stderr, "puddled: cannot keep this device's id\n");
    } else if (puddle_own_link(&ctx, address, err, sizeof err) != 0) {
        fprintf(stderr, "puddled: %s\n", err);
    } else {
        printf("Linked. This device uses the same Levee, and copies your chats from your other Puddle while both run.\n"
               "Start it with `puddled`.\n");
        rc = 0;
    }
    puddle_streams_close(ctx.streams);
    puddle_identity_close(id);
    puddle_store_close(store);
    puddle_storage_close(storage);
    return rc;
}

/* Write the whole Puddle to `path`, sealed to its own key (core/backup.h). */
static int write_backup(const puddle_config *cfg, const char *path)
{
    char err[512];
    if (need_unlocked(cfg) != 0)
        return 1;
    puddle_identity *id = puddle_identity_open(cfg->data_dir, err, sizeof err);
    if (!id) {
        fprintf(stderr, "puddled: %s\n", err);
        return 1;
    }
    int rc = puddle_backup_write(cfg, id, path, NULL, NULL, err, sizeof err);
    puddle_identity_close(id);
    if (rc != 0) {
        fprintf(stderr, "puddled: %s\n", err);
        return 1;
    }
    printf("Wrote your Puddle to %s.\n"
           "Only your recovery phrase opens it, so it can be kept anywhere. After you change your keys, it still opens\n"
           "with the phrase from before.\n", path);
    return 0;
}

/* Bring a whole Puddle back here from a backup, with the phrase that sealed it. */
static int restore_backup(const puddle_config *cfg, const char *path, const char *known_phrase = NULL)
{
    char err[512];
    puddle_backup_info info;
    if (puddle_backup_info_read(path, &info, err, sizeof err) != 0) {
        fprintf(stderr, "puddled: %s\n", err);
        return 1;
    }
    if (!puddle_console_interactive()) {
        fprintf(stderr, "puddled: --restore needs a terminal: it asks for your recovery phrase.\n");
        return 1;
    }
    if (puddle_identity_exists(cfg->data_dir)) {
        fprintf(stderr, "puddled: there is already an identity in %s, and it is not overwritten.\n", cfg->data_dir);
        return 1;
    }
    char phrase[128];
    if (known_phrase)
        snprintf(phrase, sizeof phrase, "%s", known_phrase);
    else if (read_secret("Your recovery phrase (the one you had when this backup was made): ", phrase, sizeof phrase) != 0) {
        fprintf(stderr, "puddled: no phrase given.\n");
        return 1;
    }
    int rc = puddle_backup_restore(cfg, path, phrase, &info, err, sizeof err);
    memset(phrase, 0, sizeof phrase);
    if (rc != 0) {
        fprintf(stderr, "puddled: %s\n", err);
        return 1;
    }
    if (setup_here(cfg) < 0)
        return 1;
    printf("Restored your Puddle %s here: identity, friends, chats, files, phones and profiles.\n"
           "This computer's puddle.yaml is unchanged; the one from the backup is beside it, as puddle.yaml.from-backup.\n"
           "Make sure `advertise` says where friends reach you now: when it changes, they are told.\n"
           "Don't run the old Puddle again: two Puddles with one identity get in each other's way.\n", info.id);
    return 0;
}

/* Fetch the newest backup a Levee keeps for us, and restore it: the phrase and the Levee's link are all it takes. */
static int restore_from_levee(const puddle_config *cfg, const char *link)
{
    if (!puddle_console_interactive()) {
        fprintf(stderr, "puddled: --restore needs a terminal: it asks for your recovery phrase.\n");
        return 1;
    }
    if (puddle_identity_exists(cfg->data_dir)) {
        fprintf(stderr, "puddled: there is already an identity in %s, and it is not overwritten.\n", cfg->data_dir);
        return 1;
    }
    char phrase[128], err[512] = "", path[PUDDLE_PATH_MAX];
    if (read_secret("Your LATEST recovery phrase: ", phrase, sizeof phrase) != 0) {
        fprintf(stderr, "puddled: no phrase given.\n");
        return 1;
    }
    snprintf(path, sizeof path, "%s.from-levee.puddle", cfg->data_dir);
    int rc = 1;
    if (puddle_levee_backup_fetch(link, phrase, path, err, sizeof err) != 0)
        fprintf(stderr, "puddled: %s\n", err);
    else
        rc = restore_backup(cfg, path, phrase);
    memset(phrase, 0, sizeof phrase);
    remove(path);
    return rc;
}

/* Rebuild the identity here from the latest recovery phrase and a copy of the chain, or everything from a backup. */
static int restore_identity(const puddle_config *cfg, const char *chain_path)
{
    char err[512];
    if (!chain_path) {
        fprintf(stderr, "puddled: --restore needs --from FILE: a backup, or a copy of your identity's chain.jsonl (it is\n"
                        "not secret; keep one somewhere safe). Without either, a friend's Puddle can give you your chain.\n");
        return 2;
    }
    if (strncmp(chain_path, "levee://", 8) == 0 || strncmp(chain_path, "lagoon://", 9) == 0)
        return restore_from_levee(cfg, chain_path);
    if (puddle_backup_is(chain_path))
        return restore_backup(cfg, chain_path);
    if (!puddle_console_interactive()) {
        fprintf(stderr, "puddled: --restore needs a terminal: it asks for your recovery phrase.\n");
        return 1;
    }
    if (puddle_identity_exists(cfg->data_dir)) {
        fprintf(stderr, "puddled: there is already an identity in %s, and it is not overwritten.\n", cfg->data_dir);
        return 1;
    }
    FILE *f = fopen(chain_path, "rb");
    if (!f) {
        fprintf(stderr, "puddled: cannot read %s\n", chain_path);
        return 1;
    }
    static char chain[(1 << 20) + 1];
    size_t n = fread(chain, 1, sizeof chain - 1, f);
    int too_big = fgetc(f) != EOF;
    fclose(f);
    if (too_big) {
        fprintf(stderr, "puddled: %s is too large to be a chain.\n", chain_path);
        return 1;
    }

    char phrase[128];
    if (read_secret("Your LATEST recovery phrase (the one from your most recent key change): ", phrase, sizeof phrase) != 0) {
        fprintf(stderr, "puddled: no phrase given.\n");
        return 1;
    }
    puddle_identity *id = puddle_identity_restore(cfg->data_dir, phrase, chain, n, err, sizeof err);
    memset(phrase, 0, sizeof phrase);
    if (!id) {
        fprintf(stderr, "puddled: %s\n", err);
        return 1;
    }
    char uid[PUDDLE_USER_ID_LEN + 1];
    uint64_t seq;
    puddle_identity_id(id, uid);
    puddle_identity_public(id, NULL, NULL, &seq);
    puddle_identity_close(id);
    if (setup_here(cfg) < 0)
        return 1;
    printf("Restored your identity %s here.\n"
           "Your recovery phrase is unchanged. If the old computer might be in someone else's hands, change your\n"
           "keys now with `puddled --roll`, so that anything left on it stops working.\n", uid);
    return 0;
}

int main(int argc, char **argv)
{
    const char *path = NULL;
    int init = 0, roll = 0, restore = 0, wait = 0;
    const char *chain_path = NULL, *backup_path = NULL, *accept_digits = NULL, *levee_link = NULL;
    int accept_own = 0;
    int pair = 0, levee = 0, leave_levee = 0;
    const char *ways = NULL; /* --unlock-methods, --passphrase, --add-secret, --forget KIND */
    const char *link_address = NULL, *new_address = NULL;
    int show_token = 0, unlock = 0;
    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "-c") || !strcmp(argv[i], "--config")) && i + 1 < argc) {
            path = argv[++i];
        } else if (!strcmp(argv[i], "--init")) {
            init = 1;
        } else if (!strcmp(argv[i], "--wait")) {
            wait = 1;
        } else if (!strcmp(argv[i], "--roll")) {
            roll = 1;
        } else if (!strcmp(argv[i], "--restore")) {
            restore = 1;
        } else if ((!strcmp(argv[i], "--chain") || !strcmp(argv[i], "--from")) && i + 1 < argc) {
            chain_path = argv[++i];
        } else if (!strcmp(argv[i], "--pair")) {
            pair = 1;
        } else if (!strcmp(argv[i], "--accept") && i + 1 < argc) {
            accept_digits = argv[++i];
        } else if (!strcmp(argv[i], "--accept-own") && i + 1 < argc) {
            accept_digits = argv[++i];
            accept_own = 1;
        } else if (!strcmp(argv[i], "--levee")) {
            levee = 1;
        } else if (!strcmp(argv[i], "--join-levee") && i + 1 < argc) {
            levee_link = argv[++i];
        } else if (!strcmp(argv[i], "--address") && i + 1 < argc) {
            new_address = argv[++i];
        } else if (!strcmp(argv[i], "--link-device") && i + 1 < argc) {
            link_address = argv[++i];
        } else if (!strcmp(argv[i], "--leave-levee")) {
            leave_levee = 1;
        } else if (!strcmp(argv[i], "--owner-token")) {
            show_token = 1;
        } else if (!strcmp(argv[i], "--unlock-methods")) {
            ways = "list";
        } else if (!strcmp(argv[i], "--unlock")) {
            unlock = 1;
        } else if (!strcmp(argv[i], "--passphrase")) {
            ways = "passphrase";
        } else if (!strcmp(argv[i], "--add-secret")) {
            ways = "secret";
        } else if (!strcmp(argv[i], "--forget") && i + 1 < argc) {
            ways = argv[++i];
        } else if (!strcmp(argv[i], "--backup") && i + 1 < argc) {
            backup_path = argv[++i];
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            usage(stdout);
            return 0;
        } else {
            usage(stderr);
            return 2;
        }
    }

    char err[512];
    puddle_config cfg;
    if (puddle_config_load(&cfg, path, err, sizeof err) != 0) {
        fprintf(stderr, "puddled: %s\n", err);
        return 1;
    }
    puddle_log_set_level((puddle_log_level)puddle_config_log_level(&cfg));

    if (init + roll + restore + wait + pair + levee + leave_levee + (levee_link != NULL) + (backup_path != NULL) + (accept_digits != NULL) + (link_address != NULL) + (new_address != NULL) +
            (ways != NULL) + show_token + unlock > 1) {
        usage(stderr);
        return 2;
    }
    if (unlock)
        return unlock_running(&cfg);
    if (ways)
        return unlock_methods(&cfg, ways);
    if (show_token) { /* for scripts at this computer (curl to the owner API); it is encrypted with the rest */
        char token[65];
        if (need_unlocked(&cfg) != 0)
            return 1;
        if (puddle_auth_read_token(cfg.data_dir, token) != 0) {
            fprintf(stderr, "puddled: there is no owner token yet: it is made when the Puddle first starts.\n");
            return 1;
        }
        printf("%s\n", token);
        OPENSSL_cleanse(token, sizeof token);
        return 0;
    }
    /* what goes through the running Puddle's owner API needs its token, which is encrypted: unlocked here first */
    if ((pair || accept_digits || levee || levee_link || leave_levee) && need_unlocked(&cfg) != 0)
        return 1;
    if (roll)
        return roll_keys(&cfg);
    if (restore)
        return restore_identity(&cfg, chain_path);
    if (backup_path)
        return write_backup(&cfg, backup_path);
    if (pair)
        return pair_device(&cfg);
    if (accept_digits)
        return accept_by_check(&cfg, accept_digits, accept_own);
    if (new_address) {
        if (puddle_config_set_advertise(&cfg, new_address, err, sizeof err) != 0) {
            fprintf(stderr, "puddled: %s\n", err);
            return 1;
        }
        printf("Saved: friends reach you at %s. Restart puddled, and they are told.\n", cfg.advertise);
        return 0;
    }
    if (link_address)
        return link_device(&cfg, link_address);
    if (levee)
        return levee_show(&cfg);
    if (levee_link)
        return levee_join(&cfg, levee_link);
    if (leave_levee)
        return levee_leave(&cfg);

    int unfinished = puddle_identity_unconfirmed(cfg.data_dir);
    if (!puddle_identity_exists(cfg.data_dir) || unfinished) {
        int interactive = puddle_console_interactive();
        if (wait && !interactive) {
            if (wait_for_setup(&cfg) != 0)
                return 0; /* stopped before anyone set it up */
            goto serve;
        }
        if (!init && !interactive) {
            fprintf(stderr,
                    "puddled: this Puddle has no usable identity yet. Run `puddled --init` in a terminal once: "
                    "it makes the identity and shows the recovery phrase, which must not go to a log.\n");
            return 1;
        }
        if (unfinished) {
            /* the phrase was shown last time but never confirmed; nothing can have used that identity */
            printf("An earlier setup was never finished (its recovery phrase may not have been written down), "
                   "so it is being started again.\n");
            if (puddle_identity_discard_unconfirmed(cfg.data_dir, err, sizeof err) < 0) {
                fprintf(stderr, "puddled: %s\n", err);
                return 1;
            }
        }
        char phrase[PUDDLE_PHRASE_LEN + 1];
        puddle_identity *id = puddle_identity_create(cfg.data_dir, phrase, err, sizeof err);
        if (!id) {
            fprintf(stderr, "puddled: %s\n", err);
            return 1;
        }
        puddle_identity_close(id);
        show_phrase(phrase, interactive);
        memset(phrase, 0, sizeof phrase);
        puddle_identity_confirm(cfg.data_dir); /* shown, and (in a terminal) acknowledged */
        if (setup_here(&cfg) < 0)
            return 1;
        if (interactive && ask_address(&cfg) != 0) {
            fprintf(stderr, "puddled: no address given. Set `advertise:` in puddle.yaml, or run `puddled --address ADDRESS`.\n");
            return 1;
        }
    } else if (init) {
        printf("puddled: an identity already exists in %s; nothing to do.\n", cfg.data_dir);
    }
    if (init)
        return 0;

serve:;
    /* unlock the data folder: quietly, or by asking here; with nothing to unlock it, wait locked */
    unsigned char hk[32];
    int unlocked;
    unlocked = unlock_here(&cfg);
    if (unlocked == 2 && setup_here(&cfg) == 0) /* from before encryption: encrypted now, if it can be */
        unlocked = 0;
    if (unlocked == 1) {
        if (wait_locked(&cfg) != 0)
            return 0;
        unlocked = 0;
    }
    if (unlocked < 0)
        return 1;
    {
        puddle_storage *st = puddle_storage_open_files(cfg.data_dir, NULL, 0); /* the key unlocking remembered, if any */
        int have = st && puddle_storage_history_key(st, hk) == 0;
        puddle_storage_close(st);
        if (!have)
            OPENSSL_cleanse(hk, sizeof hk);
        unlocked = have;
    }
    /* bringing a data folder up to date (storage/migrate.h) can take a while: a line at each tenth */
    puddle_server_on_progress(
        [](void *, const char *stage, uint64_t done, uint64_t total) {
            static int last = -1;
            static std::string was;
            int tenth = total ? (int)(done * 10 / total) : 0;
            if (was == stage && tenth == last)
                return;
            was = stage;
            last = tenth;
            if (strcmp(stage, "encrypt") == 0)
                puddle_log(PUDDLE_LOG_INFO, "encrypting what was kept before: %d%%", tenth * 10);
            else if (strcmp(stage, "chats") == 0)
                puddle_log(PUDDLE_LOG_INFO, "moving chats to their new folders: %llu of %llu", (unsigned long long)done,
                           (unsigned long long)total);
            else if (strcmp(stage, "names") == 0)
                puddle_log(PUDDLE_LOG_INFO, "naming files and folders by tags: %llu of %llu", (unsigned long long)done,
                           (unsigned long long)total);
            else if (strcmp(stage, "account") == 0)
                puddle_log(PUDDLE_LOG_INFO, "bringing state/ into the account log: %llu of %llu", (unsigned long long)done,
                           (unsigned long long)total);
        },
        NULL);
    puddle_server *srv = puddle_server_create_unlocked(&cfg, unlocked ? hk : NULL, err, sizeof err);
    puddle_server_on_progress(NULL, NULL);
    OPENSSL_cleanse(hk, sizeof hk);
    if (!srv) {
        puddle_log(PUDDLE_LOG_CRITICAL, "cannot start: %s", err);
        return 1;
    }
    g_server = srv;
    puddle_on_stop_signal(on_stop);
    if (g_stop) /* told to stop while setting up */
        puddle_server_stop(srv);

    puddle_log(PUDDLE_LOG_DEBUG, "logging at %s and above", puddle_log_level_name(puddle_log_get_level()));
    int rc = puddle_server_run(srv);
    puddle_server_destroy(srv);
    return rc == 0 ? 0 : 1;
}
