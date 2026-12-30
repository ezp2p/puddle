#include "service/levee_backup.h"

#include "api/levees.h"
#include "base/log.h"
#include "core/backup.h"
#include "core/identity.h"
#include "http/send.h"
#include "platform/clock.h"
#include "platform/fsutil.h"
#include "storage/storage.h"

#include <memory>
#include <openssl/crypto.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>

using namespace puddle;
using levees::Node;

namespace {

constexpr size_t CHUNK = 384 * 1024;
constexpr int64_t EVERY_MS = 24 * 3600 * 1000;
constexpr int64_t RETRY_MS = 3600 * 1000;
const char *const NOTES = "levee-backups.json";

struct Worker {
    puddle_ctx *ctx = nullptr;
    std::thread thread;
    std::mutex mu;
    std::condition_variable cv;
    bool stop = false;
    std::set<std::string> asked; /* node ids to back up to now */
};

struct Note {
    int64_t at = 0;
    bool ok = false;
};

std::map<std::string, Note> notes(puddle_ctx *ctx, const std::vector<Node> &nodes)
{
    std::map<std::string, Note> out;
    char *data = nullptr;
    size_t len = 0;
    if (puddle_record_get(ctx->storage, "state", NOTES, &data, &len) == 0) {
        const std::string all(data, len);
        for (const Node &n : nodes) {
            std::string one, ok;
            Note note;
            if (pool::json_get_raw(all, n.id.c_str(), &one) && pool::json_get_int(one, "at", &note.at)) {
                note.ok = pool::json_get_raw(one, "ok", &ok) && ok == "true";
                out[n.id] = note;
            }
        }
    }
    free(data);
    return out;
}

void keep_notes(puddle_ctx *ctx, const std::map<std::string, Note> &all)
{
    std::string out = "{";
    for (const auto &[id, n] : all)
        out += (out.size() > 1 ? ",\"" : "\"") + id + "\":{\"at\":" + std::to_string(n.at) + ",\"ok\":" + (n.ok ? "true" : "false") + "}";
    out += "}";
    puddle_record_put(ctx->storage, "state", NOTES, out.data(), out.size());
}

bool stopping(Worker *w)
{
    std::lock_guard<std::mutex> g(w->mu);
    return w->stop;
}

/* "<device>.<made ms>.puddle" */
std::string backup_name(const puddle_ctx *ctx)
{
    std::string device;
    for (const char *p = ctx->device_id; *p; p++)
        if ((*p >= 'a' && *p <= 'z') || (*p >= '0' && *p <= '9') || *p == '-')
            device += *p;
    return (device.empty() ? std::string("puddle") : device) + "." + std::to_string(puddle_wall_ms()) + ".puddle";
}

bool upload(Worker *w, const Node &node, const std::string &path)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    fseeko(f, 0, SEEK_END);
    const uint64_t total = (uint64_t)ftello(f);
    fseeko(f, 0, SEEK_SET);
    const std::string name = backup_name(w->ctx);
    std::string piece;
    bool ok = total > 0;
    for (uint64_t at = 0; ok && at < total && !stopping(w);) {
        piece.resize(CHUNK);
        piece.resize(fread(&piece[0], 1, CHUNK, f));
        if (piece.empty()) {
            ok = false;
            break;
        }
        levees::Reply r = levees::call(w->ctx, node, "POST",
                                       "backups/put?name=" + name + "&at=" + std::to_string(at) + "&total=" + std::to_string(total), piece);
        ok = r.status == 200;
        at += piece.size();
        if (ok && at == total) {
            fclose(f);
            return true;
        }
    }
    fclose(f);
    return false;
}

bool back_up(Worker *w, const Node &node)
{
    puddle_ctx *ctx = w->ctx;
    const std::string dir = std::string(ctx->config->data_dir) + "/" PUDDLE_TRASH_DIR, path = dir + "/levee-backup.puddle";
    puddle_mkdir_p(dir.c_str());
    char err[300] = "";
    if (puddle_backup_write_with(ctx->config, ctx->storage, ctx->identity, path.c_str(), nullptr, nullptr, err, sizeof err) != 0) {
        puddle_log(PUDDLE_LOG_WARN, "cannot write a backup for the Levee: %s", err);
        return false;
    }
    const bool ok = upload(w, node, path);
    remove(path.c_str());
    puddle_log(ok ? PUDDLE_LOG_INFO : PUDDLE_LOG_WARN, ok ? "backed up to the Levee at %s" : "could not back up to the Levee at %s",
               node.address.c_str());
    return ok;
}

void run(Worker *w)
{
    for (;;) {
        std::set<std::string> asked;
        {
            std::unique_lock<std::mutex> hold(w->mu);
            w->cv.wait_for(hold, std::chrono::seconds(60), [w] { return w->stop || !w->asked.empty(); });
            if (w->stop)
                return;
            asked.swap(w->asked);
        }
        const std::vector<Node> nodes = levees::all(w->ctx);
        std::map<std::string, Note> all = notes(w->ctx, nodes);
        for (const Node &n : nodes) {
            if (!n.store || stopping(w))
                continue;
            const Note last = all.count(n.id) ? all[n.id] : Note();
            if (!asked.count(n.id) && puddle_wall_ms() - last.at < (last.ok ? EVERY_MS : RETRY_MS))
                continue;
            const bool ok = back_up(w, n);
            all[n.id] = Note{ puddle_wall_ms(), ok };
            keep_notes(w->ctx, all);
        }
    }
}

void now(puddle_ctx *ctx, const char *node)
{
    Worker *w = (Worker *)ctx->levee_backup_worker;
    if (!w)
        return;
    std::lock_guard<std::mutex> g(w->mu);
    w->asked.insert(node);
    w->cv.notify_all();
}

} // namespace

void puddle_levee_backup_start(puddle_ctx *ctx)
{
    Worker *w = new Worker;
    w->ctx = ctx;
    ctx->levee_backup_worker = w;
    ctx->levee_backup = now;
    w->thread = std::thread(run, w);
}

void puddle_levee_backup_stop(puddle_ctx *ctx)
{
    Worker *w = (Worker *)ctx->levee_backup_worker;
    if (!w)
        return;
    {
        std::lock_guard<std::mutex> g(w->mu);
        w->stop = true;
        w->cv.notify_all();
    }
    w->thread.join();
    ctx->levee_backup = nullptr;
    ctx->levee_backup_worker = nullptr;
    delete w;
}

int puddle_levee_backup_fetch(const char *link, const char *phrase, const char *path, char *err, size_t errlen)
{
    levees::Link at;
    if (!levees::parse_link(link, &at) || !at.node) {
        snprintf(err, errlen, "that is not the link of a Levee that keeps backups (`leveectl link` there gives it)");
        return -1;
    }
    unsigned char seed[32];
    if (puddle_identity_sign_seed(phrase, seed) != 0) {
        snprintf(err, errlen, "that is not a recovery phrase");
        return -1;
    }
    /* who we are is the key: the Levee compares it with its owner's newest, so the sender's id only has to be an id */
    pp_signer me{};
    pp_signer_from_seed(&me, at.at.id.c_str(), seed); /* holds on to the seed, wiped once we're done */
    std::unique_ptr<unsigned char, void (*)(unsigned char *)> wipe(seed, [](unsigned char *s) { OPENSSL_cleanse(s, 32); });
    puddle_address addr;
    puddle_address_parse(at.at.address.c_str(), &addr);
    auto get = [&](const std::string &target, std::string *out) {
        puddle_send_opts o = {};
        o.peer_pub = at.at.sign.data();
        o.seal_pub = at.at.seal.data();
        o.max_body = 1024 * 1024;
        o.total_timeout_s = 120;
        puddle_net_reply r = {};
        puddle_net_send(&addr, "GET", ("/lagoon/v1/recover/" + target).c_str(), nullptr, 0, &me, at.at.id.c_str(), &o, &r);
        const bool ok = r.result == PUDDLE_NET_OK && r.status == 200;
        if (ok)
            out->assign(r.body ? r.body : "", r.body ? r.body_len : 0);
        else if (r.result != PUDDLE_NET_OK)
            snprintf(err, errlen, "cannot reach the Levee: %s", r.reason);
        else
            snprintf(err, errlen, "the Levee didn't take that phrase: is it your newest, and is this your Levee?");
        puddle_net_reply_free(&r);
        return ok;
    };
    std::string listing, list, name;
    int64_t newest = -1, size = 0;
    if (!get("backups", &listing) || !pool::json_get_raw(listing, "backups", &list))
        return -1;
    for (const std::string &b : pool::json_items(list)) {
        std::string n;
        int64_t bytes = 0;
        if (!pool::json_get(b, "name", &n) || !pool::json_get_int(b, "size", &bytes))
            continue;
        const size_t dot = n.find('.');
        const int64_t made = dot == std::string::npos ? 0 : strtoll(n.c_str() + dot + 1, nullptr, 10);
        if (made > newest) {
            newest = made;
            name = n;
            size = bytes;
        }
    }
    if (name.empty() || name.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789.-") != std::string::npos) {
        snprintf(err, errlen, "that Levee keeps no backup of yours");
        return -1;
    }
    FILE *f = fopen(path, "wb");
    if (!f) {
        snprintf(err, errlen, "cannot write %s", path);
        return -1;
    }
    bool ok = true;
    for (int64_t got = 0; ok && got < size;) {
        std::string piece;
        ok = get("backups/get?name=" + name + "&at=" + std::to_string(got), &piece);
        if (ok && piece.empty()) {
            snprintf(err, errlen, "the backup stopped short");
            ok = false;
        }
        if (ok && fwrite(piece.data(), 1, piece.size(), f) != piece.size()) {
            snprintf(err, errlen, "cannot write %s", path);
            ok = false;
        }
        got += (int64_t)piece.size();
    }
    ok = fclose(f) == 0 && ok;
    if (!ok)
        remove(path);
    return ok ? 0 : -1;
}
