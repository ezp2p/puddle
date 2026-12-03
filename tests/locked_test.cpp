/* A locked Puddle (service/locked.h): what it answers and to whom, what opens it, and that what answers must prove itself. */
#include "base/encoding.h"
#include "core/identity.h"
#include "core/keyring.h"
#include "http/client.h"
#include "service/locked.h"
#include "service/server.h"
#include "service/unlock.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static std::atomic<int> g_stop;
static puddle_config cfg;

static int ask(const char *method, const std::string &target, const char *body, std::string *out = nullptr)
{
    puddle_net_reply r;
    for (int i = 0; i < 100; i++) { /* until it listens */
        puddle_open_request(&cfg, method, target.c_str(), body, &r);
        if (r.result == PUDDLE_NET_OK)
            break;
        puddle_net_reply_free(&r);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    int status = r.result == PUDDLE_NET_OK ? r.status : -1;
    if (out && r.body)
        out->assign(r.body, r.body_len);
    puddle_net_reply_free(&r);
    return status;
}

struct Run {
    std::thread th;
    std::atomic<int> rc{ 99 };
    unsigned char hk[32] = {};
    char err[300] = "";
    Run()
    {
        g_stop = 0;
        th = std::thread([this] { rc = puddle_locked_serve(&cfg, [] { return g_stop.load(); }, hk, err, sizeof err); });
    }
    int end()
    {
        th.join();
        return rc;
    }
};

int main()
{
    std::string root = (std::filesystem::temp_directory_path() / ("puddle-locked-" + std::to_string(getpid()))).string();
    std::filesystem::create_directories(root);
    char err[300], phrase[PUDDLE_PHRASE_LEN + 1], id[PUDDLE_USER_ID_LEN + 1];
    memset(&cfg, 0, sizeof cfg);
    snprintf(cfg.dir, sizeof cfg.dir, "%s/config", root.c_str());
    snprintf(cfg.data_dir, sizeof cfg.data_dir, "%s/data", root.c_str());
    snprintf(cfg.address, sizeof cfg.address, "127.0.0.1");
    cfg.port = (uint16_t)(20000 + getpid() % 20000);
    std::filesystem::create_directories(cfg.dir);

    puddle_identity *ident = puddle_identity_create(cfg.data_dir, phrase, err, sizeof err);
    CHECK(ident != NULL);
    puddle_identity_id(ident, id);
    puddle_identity_close(ident);
    CHECK(puddle_identity_confirm(cfg.data_dir) == 0);
    unsigned char hk[32], kw[32], wrong[32];
    CHECK(puddle_unlock_setup(&cfg, "open sesame please", 0, hk, err, sizeof err) == 0);
    {   /* never started since this came in: no unlock key, so it says so and can't be */
        Run r;
        CHECK(r.end() == -1 && strstr(r.err, "started"));
    }
    /* a first start, unlocked, makes and certifies it */
    puddle_server *srv = puddle_server_create_unlocked(&cfg, hk, err, sizeof err);
    CHECK(srv != NULL);
    puddle_server_destroy(srv);
    for (int i = 0; i < 32; i++)
        kw[i] = (unsigned char)(i + 100), wrong[i] = (unsigned char)(i + 50);
    char device[53];
    memset(device, 'a', 52);
    device[52] = '\0';
    puddle_storage *st = puddle_storage_open_files(cfg.data_dir, err, sizeof err);
    char kinds[100];
    CHECK(puddle_keyring_set_device(st, hk, device, kw, err, sizeof err) == 0 && puddle_keyring_has_device(st, device));
    CHECK(puddle_keyring_kinds(st, kinds, sizeof kinds) == 0 && !strcmp(kinds, "identity,passphrase,device"));
    CHECK(puddle_keyring_remove(st, "unlock", err, sizeof err) == -1 && puddle_keyring_remove(st, "device", err, sizeof err) == -1);
    unsigned char got[32];
    CHECK(puddle_keyring_open_key(st, "device", kw, got) == 0 && !memcmp(got, hk, 32));
    CHECK(puddle_keyring_open_key(st, "passphrase", kw, got) == -1 && puddle_keyring_open_key(st, "identity", kw, got) == -1);
    CHECK(puddle_keyring_open_key(st, "history", hk, got) == 0 && puddle_keyring_open_key(st, "history", kw, got) == -1);
    puddle_storage_remember_history_key(NULL, NULL); /* as a new process would be */

    const std::string path = std::string("/unlock/v1?id=") + id;
    std::string offer, offer2;
    char body[600];
    puddle_unlock_offer o;
    {
        Run r;
        CHECK(ask("GET", path, NULL, &offer) == 200);
        CHECK(ask("GET", "/unlock/v1", NULL) == 404 && ask("GET", std::string("/unlock/v1?id=") + device, NULL) == 404);
        CHECK(ask("GET", "/health", NULL) == 404 && ask("POST", "/api/v1/devices/pair", "{}") == 404 && ask("GET", path + "&x=1", NULL) == 404);
        CHECK(offer.find(phrase) == std::string::npos);
        CHECK(puddle_unlock_offer_read(offer.data(), offer.size(), id, &o) == 0);
        CHECK(puddle_unlock_offer_read(offer.data(), offer.size(), device, &o) == -1); /* someone else's */
        for (const char *field : { "\"key\":\"", "\"sig\":\"", "\"unlock_key\":\"", "\"cert\":\"", "\"kid\":\"" }) { /* changed on the way */
            std::string bad = offer;
            size_t at = bad.find(field) + strlen(field) + 3;
            bad[at] = bad[at] == '1' ? '2' : '1';
            CHECK(puddle_unlock_offer_read(bad.data(), bad.size(), id, &o) == -1);
        }
        CHECK(puddle_unlock_offer_read(offer.data(), offer.size(), id, &o) == 0);
        CHECK(puddle_unlock_body(&o, "device", wrong, body, sizeof body) && ask("POST", path, body) == 404);
        CHECK(puddle_unlock_body(&o, "passphrase", kw, body, sizeof body) && ask("POST", path, body) == 404);
        CHECK(ask("POST", path, "{}") == 404 && ask("POST", path, "not json") == 404 && r.rc == 99);
        CHECK(puddle_unlock_body(&o, "device", kw, body, sizeof body) && strstr(body, "sealed"));
        CHECK(ask("POST", path, body) == 204);
        CHECK(r.end() == 0 && !memcmp(r.hk, hk, 32));
    }
    puddle_storage_remember_history_key(NULL, NULL);
    {   /* another start: what was sent to the last one opens nothing; the passphrase's key does */
        Run r;
        CHECK(ask("GET", path, NULL, &offer2) == 200 && offer2 != offer);
        CHECK(ask("POST", path, body) == 404 && r.rc == 99);
        CHECK(puddle_unlock_offer_read(offer2.data(), offer2.size(), id, &o) == 0);
        CHECK(puddle_keyring_passphrase_key(st, "not the passphrase", got) == 0);
        CHECK(puddle_unlock_body(&o, "passphrase", got, body, sizeof body) && ask("POST", path, body) == 404);
        CHECK(puddle_keyring_passphrase_key(st, "open sesame please", got) == 0);
        CHECK(puddle_unlock_body(&o, "passphrase", got, body, sizeof body) && ask("POST", path, body) == 204);
        CHECK(r.end() == 0 && !memcmp(r.hk, hk, 32));
    }
    {   /* told to stop */
        Run r;
        CHECK(ask("GET", path, NULL) == 200);
        g_stop = 1;
        CHECK(r.end() == 1);
    }
    /* the keys roll: the certificate is the new key's, and the phone's way in still works */
    {
        puddle_storage_remember_history_key(cfg.data_dir, hk);
        char next[PUDDLE_PHRASE_LEN + 1];
        ident = puddle_identity_open(cfg.data_dir, err, sizeof err);
        CHECK(ident != NULL);
        puddle_roll *roll = puddle_identity_roll_prepare(ident, phrase, next, err, sizeof err);
        CHECK(roll && puddle_identity_roll_commit(ident, roll, err, sizeof err) == 0);
        puddle_identity_close(ident);
        puddle_storage_remember_history_key(NULL, NULL);
        Run r;
        CHECK(ask("GET", path, NULL, &offer) == 200 && puddle_unlock_offer_read(offer.data(), offer.size(), id, &o) == 0 && o.head.seq == 1);
        CHECK(puddle_unlock_body(&o, "device", kw, body, sizeof body) && ask("POST", path, body) == 204 && r.end() == 0);
    }
    CHECK(puddle_keyring_remove_device(st, device, err, sizeof err) == 0 && puddle_keyring_remove_device(st, device, err, sizeof err) == 1);
    CHECK(puddle_keyring_open_key(st, "device", kw, got) == -1);
    puddle_storage_close(st);
    std::filesystem::remove_all(root);
    if (failures)
        fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
