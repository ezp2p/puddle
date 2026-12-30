#include "core/account.h"

#include "base/hash.h"
#include "base/json.h"
#include "base/log.h"
#include "platform/clock.h"

#include <openssl/rand.h>

#include <algorithm>
#include <errno.h>
#include <map>
#include <set>
#include <mutex>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <vector>

namespace {

constexpr size_t kDayMax = (size_t)256 * 1024 * 1024; /* one day's events, read at once */
constexpr size_t kKeyMax = 256;

struct Record {
    std::map<std::string, std::string> fields; /* name: the value's JSON */
    int uses = 0;
};

using Kind = std::map<std::string, Record>;

struct Event {
    int64_t ts = 0;
    std::string id, op, kind, key;
    std::vector<std::pair<std::string, std::string>> set; /* name, JSON */
    std::vector<std::string> unset;
};

bool kind_ok(const char *k)
{
    size_t n = strlen(k);
    if (n == 0 || n > 32)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!((k[i] >= 'a' && k[i] <= 'z') || k[i] == '-'))
            return false;
    return true;
}

bool key_ok(const char *k)
{
    size_t n = strlen(k);
    return n > 0 && n <= kKeyMax;
}

/* "YYYY-MM-DD" of a UTC time in ms */
std::string day_of(int64_t ms)
{
    int64_t z = (ms >= 0 ? ms / 86400000 : (ms - 86399999) / 86400000) + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = yoe + era * 400, doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    int64_t d = doy - (153 * mp + 2) / 5 + 1, m = mp + (mp < 10 ? 3 : -9);
    char out[16];
    snprintf(out, sizeof out, "%04lld-%02lld-%02lld", (long long)(y + (m <= 2)), (long long)m, (long long)d);
    return out;
}

std::string unquote(puddle_span s)
{
    std::vector<char> buf(s.len + 1);
    if (puddle_json_string(s, buf.data(), buf.size()) != 0)
        return std::string();
    return buf.data();
}

/* the fields of a JSON object; false if it isn't one */
bool fields_of(const char *json, size_t len, std::map<std::string, std::string> &out)
{
    if (!puddle_json_valid_object(json, len))
        return false;
    puddle_span obj = { json, len }, k, v;
    size_t cur = 0;
    int r;
    while ((r = puddle_json_object_next(obj, &cur, &k, &v)) == 1) {
        std::string name = unquote(k);
        if (name.empty())
            return false;
        out[name] = std::string(v.p, v.len);
    }
    return r == 0;
}

bool int_of(const std::string &json, int64_t &out)
{
    puddle_span v = { json.data(), json.size() };
    return puddle_json_int64(v, &out) == 0;
}

/* the event in `e`, from its JSON */
bool parse_event(const char *json, size_t len, Event &e)
{
    puddle_span v;
    if (puddle_json_member(json, len, "ts", &v) != 0 || puddle_json_int64(v, &e.ts) != 0)
        return false;
    if (puddle_json_member(json, len, "op", &v) != 0 || (e.op = unquote(v)).empty())
        return false;
    if (puddle_json_member(json, len, "kind", &v) != 0 || (e.kind = unquote(v)).empty() || !kind_ok(e.kind.c_str()))
        return false;
    if (puddle_json_member(json, len, "key", &v) != 0 || (e.key = unquote(v)).empty())
        return false;
    if (puddle_json_member(json, len, "set", &v) == 0) {
        size_t cur = 0;
        puddle_span k, val;
        int r;
        while ((r = puddle_json_object_next(v, &cur, &k, &val)) == 1)
            e.set.emplace_back(unquote(k), std::string(val.p, val.len));
        if (r < 0)
            return false;
    }
    if (puddle_json_member(json, len, "unset", &v) == 0) {
        size_t cur = 0;
        puddle_span item;
        int r;
        while ((r = puddle_json_array_next(v, &cur, &item)) == 1)
            e.unset.push_back(unquote(item));
        if (r < 0)
            return false;
    }
    return e.op == "set" || e.op == "raise" || e.op == "drop" || e.op == "use";
}

} // namespace

struct puddle_account {
    std::mutex mu;
    puddle_storage *st = nullptr;
    std::map<std::string, Kind> kinds;
    int64_t last_ts = 0;     /* the latest event applied: one made here comes after it */
    uint64_t applied = 0;
    puddle_account_sign_fn sign = nullptr;
    void *sign_user = nullptr;

    /* the rules (core/account.h); every event goes through here, in (ts, id) order */
    void apply(const Event &e)
    {
        Kind &k = kinds[e.kind];
        if (e.op == "drop") {
            k.erase(e.key);
        } else if (e.op == "use") {
            auto r = k.find(e.key);
            int64_t limit;
            if (r != k.end() && r->second.fields.count("uses") && int_of(r->second.fields["uses"], limit) && r->second.uses < limit)
                r->second.uses++;
        } else {
            Record &r = k[e.key];
            for (const auto &[name, val] : e.set) {
                if (e.op == "raise") {
                    int64_t now, want;
                    auto f = r.fields.find(name);
                    if (!int_of(val, want) || (f != r.fields.end() && int_of(f->second, now) && now >= want))
                        continue;
                }
                r.fields[name] = val;
            }
            for (const auto &name : e.unset)
                r.fields.erase(name);
        }
        if (e.ts > last_ts)
            last_ts = e.ts;
        applied++;
    }

    /* every event kept, in order */
    bool replay()
    {
        std::vector<std::string> days;
        if (puddle_blob_list(
                st, PUDDLE_ACCOUNT_DIR,
                [](void *u, const char *name, int is_folder) {
                    size_t n = strlen(name);
                    if (!is_folder && n == 16 && !strcmp(name + 10, ".jsonl"))
                        ((std::vector<std::string> *)u)->push_back(name);
                    return 0;
                },
                &days) != 0)
            return false;
        std::sort(days.begin(), days.end());
        for (const std::string &day : days) {
            std::string path = std::string(PUDDLE_ACCOUNT_DIR "/") + day;
            char *raw;
            size_t n;
            if (puddle_blob_get_log(st, path.c_str(), kDayMax, 1, &raw, &n) != 0) {
                puddle_log(PUDDLE_LOG_WARN, "account: cannot read %s: %s", path.c_str(), strerror(errno));
                return false;
            }
            std::vector<Event> evs;
            for (size_t at = 0; at < n;) {
                const char *line = raw + at;
                const char *nl = (const char *)memchr(line, '\n', n - at);
                size_t len = nl ? (size_t)(nl - line) : n - at;
                at += len + 1;
                puddle_span ev, id;
                Event e;
                char hex[65];
                if (len == 0)
                    continue;
                if (puddle_json_member(line, len, "event", &ev) != 0 || puddle_json_member(line, len, "id", &id) != 0 ||
                    !parse_event(ev.p, ev.len, e)) {
                    puddle_log(PUDDLE_LOG_WARN, "account: skipping a damaged event in %s", path.c_str());
                    continue;
                }
                puddle_sha256_hex(ev.p, ev.len, hex);
                if (unquote(id) != hex) {
                    puddle_log(PUDDLE_LOG_WARN, "account: skipping an event in %s whose id isn't its hash", path.c_str());
                    continue;
                }
                e.id = hex;
                evs.push_back(std::move(e));
            }
            free(raw);
            std::sort(evs.begin(), evs.end(), [](const Event &x, const Event &y) { return x.ts != y.ts ? x.ts < y.ts : x.id < y.id; });
            for (size_t i = 0; i < evs.size(); i++)
                if (i == 0 || evs[i].id != evs[i - 1].id) /* the same event twice is one */
                    apply(evs[i]);
        }
        return true;
    }

    /* Make an event, keep it, apply it. Caller holds the lock. `ts` 0: now (after the last one); `nonce`: so that two
     * events alike made in the same instant are still two. */
    int add(const char *op, const std::string &kind, const std::string &key, const std::vector<std::pair<std::string, std::string>> &set,
            const std::vector<std::string> &unset, int64_t ts, bool nonce)
    {
        if (ts == 0) {
            ts = puddle_wall_ms();
            if (ts <= last_ts)
                ts = last_ts + 1;
        }
        size_t cap = 512 + key.size() * 6;
        for (const auto &[n, v] : set)
            cap += n.size() * 6 + v.size() + 8;
        for (const auto &n : unset)
            cap += n.size() * 6 + 8;
        std::vector<char> buf(cap);
        puddle_jw w;
        puddle_jw_init(&w, buf.data(), cap);
        puddle_jw_object(&w);
        puddle_jw_num(&w, "v", 1);
        puddle_jw_str(&w, "op", op);
        puddle_jw_str(&w, "kind", kind.c_str());
        puddle_jw_str(&w, "key", key.c_str());
        puddle_jw_num(&w, "ts", ts);
        if (nonce) {
            unsigned char r[6];
            char hex[13];
            if (RAND_bytes(r, sizeof r) != 1)
                return -1;
            puddle_hex_encode(r, sizeof r, hex);
            puddle_jw_str(&w, "n", hex);
        }
        if (!set.empty() || !strcmp(op, "set")) {
            puddle_jw_key(&w, "set");
            puddle_jw_object(&w);
            for (const auto &[n, v] : set) {
                puddle_jw_key(&w, n.c_str());
                puddle_jw_raw(&w, v.data(), v.size());
            }
            puddle_jw_end_object(&w);
        }
        if (!unset.empty()) {
            puddle_jw_key(&w, "unset");
            puddle_jw_array(&w);
            for (const auto &n : unset)
                puddle_jw_string(&w, n.c_str());
            puddle_jw_end_array(&w);
        }
        puddle_jw_end_object(&w);
        size_t len = puddle_jw_finish(&w);
        if (!len) {
            errno = EOVERFLOW;
            return -1;
        }
        char id[65];
        puddle_sha256_hex(buf.data(), len, id);
        char sig[PUDDLE_ACCOUNT_SIG_MAX] = "";
        if (sign && sign(sign_user, buf.data(), len, sig, sizeof sig) != 0) {
            puddle_log(PUDDLE_LOG_WARN, "account: cannot sign an event");
            return -1;
        }
        std::string line = "{\"id\":\"" + std::string(id) + "\",\"rts\":" + std::to_string(puddle_wall_ms()) + ",\"event\":" +
                           std::string(buf.data(), len) + ",\"sig\":\"" + sig + "\"}\n";
        std::string path = std::string(PUDDLE_ACCOUNT_DIR "/") + day_of(ts) + ".jsonl";
        if (puddle_blob_append(st, path.c_str(), line.data(), line.size()) != 0)
            return -1;
        if (ts < last_ts) { /* before what is applied (an import): replayed in its place */
            return rebuild() ? 0 : -1;
        }
        Event e;
        e.ts = ts;
        e.id = id;
        e.op = op;
        e.kind = kind;
        e.key = key;
        e.set = set;
        e.unset = unset;
        apply(e);
        return 0;
    }

    /* the whole state again, from what is kept (events added before what was applied) */
    bool rebuild()
    {
        kinds.clear();
        applied = 0;
        last_ts = 0;
        return replay();
    }

    /* every day file there is, sorted */
    bool day_files(std::vector<std::string> &days)
    {
        if (puddle_blob_list(
                st, PUDDLE_ACCOUNT_DIR,
                [](void *u, const char *name, int is_folder) {
                    size_t n = strlen(name);
                    if (!is_folder && n == 16 && !strcmp(name + 10, ".jsonl"))
                        ((std::vector<std::string> *)u)->push_back(name);
                    return 0;
                },
                &days) != 0)
            return false;
        std::sort(days.begin(), days.end());
        return true;
    }

    /* one day's lines, each event's bytes and signature, in the order kept, each once */
    bool day_lines(const std::string &day, std::vector<std::pair<std::string, std::string>> &out)
    {
        std::string path = std::string(PUDDLE_ACCOUNT_DIR "/") + day + ".jsonl";
        if (puddle_blob_exists(st, path.c_str()) != 1)
            return true;
        char *raw;
        size_t n;
        if (puddle_blob_get_log(st, path.c_str(), kDayMax, 1, &raw, &n) != 0)
            return false;
        std::set<std::string> seen;
        for (size_t at = 0; at < n;) {
            const char *line = raw + at;
            const char *nl = (const char *)memchr(line, '\n', n - at);
            size_t len = nl ? (size_t)(nl - line) : n - at;
            at += len + 1;
            puddle_span ev, sig;
            if (len == 0 || puddle_json_member(line, len, "event", &ev) != 0)
                continue;
            std::string event(ev.p, ev.len);
            if (!seen.insert(event).second)
                continue;
            out.emplace_back(std::move(event), puddle_json_member(line, len, "sig", &sig) == 0 ? unquote(sig) : std::string());
        }
        free(raw);
        return true;
    }

    /* put, the lock held */
    int put(const std::string &kind, const std::string &key, const char *json, size_t len)
    {
        std::map<std::string, std::string> want;
        if (!fields_of(json, len, want)) {
            errno = EINVAL;
            return -1;
        }
        Kind &k = kinds[kind];
        auto r = k.find(key);
        std::vector<std::pair<std::string, std::string>> set;
        std::vector<std::string> unset;
        for (const auto &[n, v] : want)
            if (r == k.end() || !r->second.fields.count(n) || r->second.fields[n] != v)
                set.emplace_back(n, v);
        if (r != k.end())
            for (const auto &[n, v] : r->second.fields)
                if (!want.count(n))
                    unset.push_back(n);
        if (r != k.end() && set.empty() && unset.empty())
            return 0; /* nothing new */
        return add("set", kind, key, set, unset, 0, true);
    }
};

static void *make_account(puddle_storage *st)
{
    puddle_account *a = new (std::nothrow) puddle_account();
    if (!a)
        return NULL;
    a->st = st;
    if (!a->replay()) {
        delete a;
        return NULL;
    }
    return a;
}

static void free_account(void *a)
{
    delete (puddle_account *)a;
}

extern "C" {

puddle_account *puddle_account_of(puddle_storage *st)
{
    if (!st)
        return NULL;
    return (puddle_account *)puddle_storage_attached(st, "account", make_account, free_account);
}

void puddle_account_set_signer(puddle_account *a, puddle_account_sign_fn sign, void *user)
{
    std::lock_guard<std::mutex> hold(a->mu);
    a->sign = sign;
    a->sign_user = user;
}

int puddle_account_get(puddle_account *a, const char *kind, const char *key, char **json, size_t *len)
{
    *json = NULL;
    *len = 0;
    if (!a || !kind_ok(kind) || !key_ok(key)) {
        errno = EINVAL;
        return -1;
    }
    std::lock_guard<std::mutex> hold(a->mu);
    auto k = a->kinds.find(kind);
    if (k == a->kinds.end())
        return 1;
    auto r = k->second.find(key);
    if (r == k->second.end())
        return 1;
    std::string out = "{";
    for (const auto &[n, v] : r->second.fields) {
        if (out.size() > 1)
            out += ',';
        char q[600];
        puddle_jw w;
        puddle_jw_init(&w, q, sizeof q);
        puddle_jw_string(&w, n.c_str());
        size_t ql = puddle_jw_finish(&w);
        out.append(q, ql);
        out += ':';
        out += v;
    }
    out += '}';
    char *buf = (char *)malloc(out.size() + 1);
    if (!buf)
        return -1;
    memcpy(buf, out.c_str(), out.size() + 1);
    *json = buf;
    *len = out.size();
    return 0;
}

int puddle_account_put(puddle_account *a, const char *kind, const char *key, const char *json, size_t len)
{
    if (!a || !kind_ok(kind) || !key_ok(key)) {
        errno = EINVAL;
        return -1;
    }
    std::lock_guard<std::mutex> hold(a->mu);
    return a->put(kind, key, json, len);
}

int puddle_account_raise(puddle_account *a, const char *kind, const char *key, const char *field, int64_t value)
{
    if (!a || !kind_ok(kind) || !key_ok(key) || !field || !*field) {
        errno = EINVAL;
        return -1;
    }
    std::lock_guard<std::mutex> hold(a->mu);
    auto k = a->kinds.find(kind);
    if (k != a->kinds.end()) {
        auto r = k->second.find(key);
        int64_t now;
        if (r != k->second.end() && r->second.fields.count(field) && int_of(r->second.fields[field], now) && now >= value)
            return 0; /* nothing new */
    }
    return a->add("raise", kind, key, { { field, std::to_string(value) } }, {}, 0, true);
}

int puddle_account_remove(puddle_account *a, const char *kind, const char *key)
{
    if (!a || !kind_ok(kind) || !key_ok(key)) {
        errno = EINVAL;
        return -1;
    }
    std::lock_guard<std::mutex> hold(a->mu);
    auto k = a->kinds.find(kind);
    if (k == a->kinds.end() || !k->second.count(key))
        return 0;
    return a->add("drop", kind, key, {}, {}, 0, true);
}

int puddle_account_each(puddle_account *a, const char *kind, puddle_account_fn fn, void *user)
{
    if (!a || !kind_ok(kind)) {
        errno = EINVAL;
        return -1;
    }
    std::vector<std::string> keys;
    {
        std::lock_guard<std::mutex> hold(a->mu);
        auto k = a->kinds.find(kind);
        if (k == a->kinds.end())
            return 0;
        for (const auto &[key, r] : k->second)
            keys.push_back(key);
    }
    for (const std::string &key : keys) { /* fn may change records: each is read as it is when its turn comes */
        char *json;
        size_t len;
        if (puddle_account_get(a, kind, key.c_str(), &json, &len) != 0)
            continue;
        int stop = fn(user, key.c_str(), json, len);
        free(json);
        if (stop)
            break;
    }
    return 0;
}

int puddle_account_sync(puddle_account *a, const char *kind, size_t n, const char *const *keys, const char *const *jsons)
{
    if (!a || !kind_ok(kind)) {
        errno = EINVAL;
        return -1;
    }
    std::lock_guard<std::mutex> hold(a->mu);
    std::map<std::string, std::string> want;
    for (size_t i = 0; i < n; i++) {
        if (!key_ok(keys[i])) {
            errno = EINVAL;
            return -1;
        }
        want[keys[i]] = jsons[i];
    }
    std::vector<std::string> gone;
    auto k = a->kinds.find(kind);
    if (k != a->kinds.end())
        for (const auto &[key, r] : k->second)
            if (!want.count(key))
                gone.push_back(key);
    for (const std::string &key : gone)
        if (a->add("drop", kind, key, {}, {}, 0, true) != 0)
            return -1;
    for (const auto &[key, json] : want)
        if (a->put(kind, key, json.data(), json.size()) != 0)
            return -1;
    return 0;
}

int puddle_account_use(puddle_account *a, const char *kind, const char *key)
{
    if (!a || !kind_ok(kind) || !key_ok(key)) {
        errno = EINVAL;
        return -1;
    }
    std::lock_guard<std::mutex> hold(a->mu);
    auto k = a->kinds.find(kind);
    if (k == a->kinds.end())
        return 0;
    auto r = k->second.find(key);
    int64_t limit;
    if (r == k->second.end() || !r->second.fields.count("uses") || !int_of(r->second.fields["uses"], limit) || r->second.uses >= limit)
        return 0;
    int before = r->second.uses;
    if (a->add("use", kind, key, {}, {}, 0, true) != 0)
        return -1;
    return a->kinds[kind][key].uses > before ? 1 : 0;
}

int puddle_account_uses(puddle_account *a, const char *kind, const char *key)
{
    if (!a || !kind_ok(kind) || !key_ok(key))
        return 0;
    std::lock_guard<std::mutex> hold(a->mu);
    auto k = a->kinds.find(kind);
    if (k == a->kinds.end())
        return 0;
    auto r = k->second.find(key);
    return r == k->second.end() ? 0 : r->second.uses;
}

int puddle_account_import(puddle_account *a, const char *kind, const char *key, const char *json, size_t len, int64_t ts)
{
    std::map<std::string, std::string> f;
    if (!a || !kind_ok(kind) || !key_ok(key) || ts <= 0 || !fields_of(json, len, f)) {
        errno = EINVAL;
        return -1;
    }
    std::vector<std::pair<std::string, std::string>> set(f.begin(), f.end());
    std::lock_guard<std::mutex> hold(a->mu);
    return a->add("set", kind, key, set, {}, ts, false);
}

int puddle_account_days(puddle_account *a, puddle_account_day_fn fn, void *user)
{
    std::lock_guard<std::mutex> hold(a->mu);
    std::vector<std::string> days;
    if (!a->day_files(days))
        return -1;
    for (const std::string &name : days) {
        std::string day = name.substr(0, 10);
        std::vector<std::pair<std::string, std::string>> lines;
        if (!a->day_lines(day, lines))
            return -1;
        if (fn(user, day.c_str(), lines.size()))
            break;
    }
    return 0;
}

int puddle_account_day(puddle_account *a, const char *day, size_t offset, puddle_account_line_fn fn, void *user)
{
    std::vector<std::pair<std::string, std::string>> lines;
    if (!day || strlen(day) != 10 || strspn(day, "0123456789-") != 10)
        return -1;
    {
        std::lock_guard<std::mutex> hold(a->mu);
        if (!a->day_lines(day, lines))
            return -1;
    }
    for (size_t i = offset; i < lines.size(); i++)
        if (fn(user, lines[i].first.data(), lines[i].first.size(), lines[i].second.c_str()))
            break;
    return 0;
}

int puddle_account_merge(puddle_account *a, const puddle_account_event *events, size_t n)
{
    std::lock_guard<std::mutex> hold(a->mu);
    std::map<std::string, std::set<std::string>> held; /* by day */
    int added = 0;
    for (size_t i = 0; i < n; i++) {
        const puddle_account_event &in = events[i];
        Event e;
        if (!in.event || in.len == 0 || memchr(in.event, '\n', in.len) || !puddle_json_valid_object(in.event, in.len) ||
            !parse_event(in.event, in.len, e) || e.ts < 0 || (in.sig && strpbrk(in.sig, "\"\\\n")))
            return -1;
        std::string day = day_of(e.ts), event(in.event, in.len);
        auto known = held.find(day);
        if (known == held.end()) {
            std::vector<std::pair<std::string, std::string>> lines;
            if (!a->day_lines(day, lines))
                return -1;
            known = held.emplace(day, std::set<std::string>()).first;
            for (auto &l : lines)
                known->second.insert(std::move(l.first));
        }
        if (!known->second.insert(event).second)
            continue;
        char id[65];
        puddle_sha256_hex(in.event, in.len, id);
        std::string line = "{\"id\":\"" + std::string(id) + "\",\"rts\":" + std::to_string(puddle_wall_ms()) + ",\"event\":" + event +
                           ",\"sig\":\"" + (in.sig ? in.sig : "") + "\"}\n";
        std::string path = std::string(PUDDLE_ACCOUNT_DIR "/") + day + ".jsonl";
        if (puddle_blob_append(a->st, path.c_str(), line.data(), line.size()) != 0)
            return -1;
        added++;
    }
    if (added && !a->rebuild())
        return -1;
    return added;
}

void puddle_account_digest(puddle_account *a, char out[65])
{
    std::lock_guard<std::mutex> hold(a->mu);
    std::string all;
    for (const auto &[kind, k] : a->kinds)
        for (const auto &[key, r] : k) {
            all += kind + '\0' + key + '\0' + std::to_string(r.uses) + '\0';
            for (const auto &[n, v] : r.fields)
                all += n + '\0' + v + '\0';
            all += '\n';
        }
    puddle_sha256_hex(all.data(), all.size(), out);
}

uint64_t puddle_account_events(puddle_account *a)
{
    std::lock_guard<std::mutex> hold(a->mu);
    return a->applied;
}

} // extern "C"
