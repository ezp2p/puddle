#include "config.h"

#include "pool/event.hpp"

#include <vector>
#include <cstdlib>
#include <yaml-cpp/yaml.h>

#include "platform/compat.h"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <set>

namespace levee {

static bool unsigned_of(const YAML::Node &n, const char *what, unsigned max, unsigned &out, std::string &err)
{
    try {
        long long v = n.as<long long>();
        if (v < 0 || (unsigned long long)v > max) {
            err = std::string(what) + ": out of range";
            return false;
        }
        out = (unsigned)v;
        return true;
    } catch (...) {
        err = std::string(what) + ": not a number";
        return false;
    }
}

static bool check_keys(const YAML::Node &n, const std::set<std::string> &allowed, const std::string &where, std::string &err)
{
    for (auto it = n.begin(); it != n.end(); ++it) {
        std::string k = it->first.as<std::string>();
        if (!allowed.count(k)) {
            err = "unknown setting " + where + k;
            return false;
        }
    }
    return true;
}

/* "https://host[:port]" (or http://, for one on this machine's own network) */
static bool endpoint_of(std::string text, S3Config &out)
{
    if (text.rfind("https://", 0) == 0)
        text.erase(0, 8);
    else if (text.rfind("http://", 0) == 0)
        text.erase(0, 7), out.tls = false;
    while (!text.empty() && text.back() == '/')
        text.pop_back();
    if (text.empty() || text.find_first_of("/?# ") != std::string::npos)
        return false;
    out.port = out.tls ? 443 : 80;
    const size_t colon = text.rfind(':');
    if (colon != std::string::npos && text.find(']', colon) == std::string::npos) {
        const long p = strtol(text.c_str() + colon + 1, nullptr, 10);
        if (p < 1 || p > 65535)
            return false;
        out.port = (unsigned)p;
        text.erase(colon);
    }
    if (text.size() > 2 && text.front() == '[' && text.back() == ']')
        text = text.substr(1, text.size() - 2);
    out.host = text;
    return !out.host.empty();
}

static bool snapshots_of(const YAML::Node &n, SnapshotConfig &out, std::string &err)
{
    if (!n.IsMap() || !check_keys(n, {"dir", "every_hours", "keep", "s3"}, "snapshots.", err))
        return err.empty() ? (err = "snapshots: a map", false) : false;
    if (n["dir"])
        out.dir = n["dir"].as<std::string>();
    if (n["every_hours"]) {
        out.every_hours = n["every_hours"].as<double>();
        if (!(out.every_hours > 0 && out.every_hours <= 24 * 365)) {
            err = "snapshots.every_hours: out of range";
            return false;
        }
    }
    if (n["keep"] && !unsigned_of(n["keep"], "snapshots.keep", 1000000, out.keep, err))
        return false;
    if (YAML::Node s = n["s3"]) {
        S3Config &c = out.s3;
        if (!s.IsMap() || !check_keys(s, {"endpoint", "region", "bucket", "prefix", "access_key", "secret_key", "secret_key_file",
                                          "path_style", "ca_file"},
                                      "snapshots.s3.", err))
            return err.empty() ? (err = "snapshots.s3: a map", false) : false;
        auto text = [&](const char *key, std::string &to) {
            if (s[key])
                to = s[key].as<std::string>();
        };
        std::string endpoint, secret_file;
        text("endpoint", endpoint);
        text("region", c.region);
        text("bucket", c.bucket);
        text("prefix", c.prefix);
        text("access_key", c.access_key);
        text("secret_key", c.secret_key);
        text("secret_key_file", secret_file);
        text("ca_file", c.ca_file);
        if (s["path_style"])
            c.path_style = s["path_style"].as<bool>();
        /* the keys may come from the environment instead, so they needn't be in the file */
        if (const char *e = getenv("LEVEE_S3_ACCESS_KEY"); e && *e)
            c.access_key = e;
        if (const char *e = getenv("LEVEE_S3_SECRET_KEY"); e && *e)
            c.secret_key = e;
        if (!secret_file.empty()) {
            std::ifstream in(secret_file);
            if (!std::getline(in, c.secret_key)) {
                err = "snapshots.s3.secret_key_file: cannot read " + secret_file;
                return false;
            }
            while (!c.secret_key.empty() && (unsigned char)c.secret_key.back() <= ' ')
                c.secret_key.pop_back();
        }
        if (!endpoint_of(endpoint, c) || c.bucket.empty() || c.access_key.empty() || c.secret_key.empty()) {
            err = "snapshots.s3: needs an endpoint (https://host), a bucket, an access_key and a secret_key";
            return false;
        }
    }
    return true;
}

bool load_config(const std::string &path, Config &c, std::string &err)
{
    YAML::Node root;
    try {
        root = YAML::LoadFile(path);
    } catch (const std::exception &e) {
        err = path + ": " + e.what();
        return false;
    }
    if (!root.IsMap()) {
        err = path + ": not a map of settings";
        return false;
    }
    if (!check_keys(root, {"listen", "port", "address", "data_dir", "unlock_secret_file", "join_token", "join_expiry_hours", "threads", "spool", "files", "turn", "trusted_proxies", "roles", "voice_port", "location", "store", "snapshots"}, "", err))
        return false;
    try {
        if (root["listen"])
            c.listen = root["listen"].as<std::string>();
        if (root["port"] && !unsigned_of(root["port"], "port", 65535, c.port, err))
            return false;
        if (root["address"])
            c.address = root["address"].as<std::string>();
        if (root["data_dir"])
            c.data_dir = root["data_dir"].as<std::string>();
        if (root["join_token"]) {
            c.join_token = root["join_token"].as<std::string>();
            if (!c.join_token.empty() &&
                (c.join_token.size() != 26 || c.join_token.find_first_not_of("abcdefghijklmnopqrstuvwxyz234567") != std::string::npos)) {
                err = "join_token: 26 characters of a-z and 2-7 (for example: head -c 16 /dev/urandom | base32 | tr A-Z a-z | tr -d =)";
                return false;
            }
        }
        if (root["join_expiry_hours"]) {
            c.join_expiry_hours = root["join_expiry_hours"].as<double>();
            if (!(c.join_expiry_hours > 0 && c.join_expiry_hours <= 24 * 365)) {
                err = "join_expiry_hours: out of range";
                return false;
            }
        }
        /* LEVEE_ROLE_<NAME> and LEVEE_LOCATION win over the file, so a container is given a new role without editing it.
         * LEVEE_ROLES, the whole list, is what releases before these took: still read, under them */
        std::vector<std::string> names;
        const char *env = getenv("LEVEE_ROLES");
        if (env && *env) {
            std::string one;
            for (const char *ch = env;; ch++) {
                if (*ch && *ch != ',' && *ch != ' ') {
                    one += *ch;
                    continue;
                }
                if (!one.empty())
                    names.push_back(one);
                one.clear();
                if (!*ch)
                    break;
            }
        } else if (YAML::Node r = root["roles"]) {
            if (!r.IsSequence() || r.size() == 0) {
                err = "roles: a list of relay, seed, voice and store";
                return false;
            }
            for (const auto &n : r)
                names.push_back(n.as<std::string>());
        }
        if (!names.empty()) {
            c.roles = Roles{ false, false, false, false };
            for (const std::string &name : names) {
                if (name == "relay")
                    c.roles.relay = true;
                else if (name == "seed")
                    c.roles.seed = true;
                else if (name == "voice")
                    c.roles.voice = true;
                else if (name == "store")
                    c.roles.store = true;
                else {
                    err = "roles: what is `" + name + "`? (relay, seed, voice, store)";
                    return false;
                }
            }
        }
        static const struct {
            const char *var;
            bool Roles::*on;
        } role_vars[] = { { "LEVEE_ROLE_RELAY", &Roles::relay }, { "LEVEE_ROLE_SEED", &Roles::seed },
                          { "LEVEE_ROLE_VOICE", &Roles::voice }, { "LEVEE_ROLE_STORE", &Roles::store } };
        for (const auto &r : role_vars) {
            const char *v = getenv(r.var);
            if (!v || !*v)
                continue;
            if (strcmp(v, "0") != 0 && strcmp(v, "1") != 0) {
                err = std::string(r.var) + ": 1 (on) or 0 (off)";
                return false;
            }
            c.roles.*r.on = *v == '1';
        }
        if (!c.roles.relay && !c.roles.node()) {
            err = "roles: every one is off; a Levee needs at least one of relay, seed, voice and store";
            return false;
        }
        if (root["voice_port"] && !unsigned_of(root["voice_port"], "voice_port", 65535, c.voice_port, err))
            return false;
        const char *where = getenv("LEVEE_LOCATION");
        if ((where && *where) || root["location"]) {
            c.location = where && *where ? where : root["location"].as<std::string>();
            if (!c.location.empty() && !puddle::pool::location_ok(c.location)) {
                err = "location: " + c.location + " is not an ISO 3166 code such as AU or AU-WA";
                return false;
            }
        }
        if (YAML::Node s = root["store"]) {
            if (!s.IsMap() || !check_keys(s, {"keep"}, "store.", err))
                return err.empty() ? (err = "store: a map", false) : false;
            if (s["keep"]) {
                const std::string text = s["keep"].as<std::string>();
                if (text == "0")
                    c.store_keep = 0;
                else if (!unsigned_of(s["keep"], "store.keep", 1000, c.store_keep, err))
                    return false;
            }
        }
        if (YAML::Node s = root["snapshots"]) {
            if (!snapshots_of(s, c.snapshots, err))
                return false;
        }
        if (root["unlock_secret_file"])
            c.unlock_secret_file = root["unlock_secret_file"].as<std::string>();
        if (root["threads"] && !unsigned_of(root["threads"], "threads", 64, c.threads, err))
            return false;
        if (YAML::Node s = root["spool"]) {
            if (!s.IsMap() || !check_keys(s, {"max_mb", "keep_days"}, "spool.", err))
                return err.empty() ? (err = "spool: a map", false) : false;
            unsigned v;
            if (s["max_mb"]) {
                if (!unsigned_of(s["max_mb"], "spool.max_mb", 1u << 20, v, err))
                    return false;
                c.spool_max_bytes = (uint64_t)v << 20;
            }
            if (s["keep_days"]) { /* a fraction is taken: 0.5 is twelve hours */
                double d = -1;
                try {
                    d = s["keep_days"].as<double>();
                } catch (...) {
                    err = "spool.keep_days: not a number";
                    return false;
                }
                if (!(d > 0 && d <= 3650)) {
                    err = "spool.keep_days: out of range";
                    return false;
                }
                c.spool_keep_days = d;
            }
        }
        if (YAML::Node f = root["files"]) {
            if (!f.IsMap() || !check_keys(f, {"max_mb", "total_mb", "keep_days"}, "files.", err))
                return err.empty() ? (err = "files: a map", false) : false;
            unsigned v;
            if (f["max_mb"]) {
                if (!unsigned_of(f["max_mb"], "files.max_mb", 1u << 20, v, err))
                    return false;
                c.file_max_bytes = (uint64_t)v << 20;
            }
            if (f["total_mb"]) {
                if (!unsigned_of(f["total_mb"], "files.total_mb", 1u << 24, v, err))
                    return false;
                c.files_max_bytes = (uint64_t)v << 20;
            }
            if (f["keep_days"]) {
                if (!unsigned_of(f["keep_days"], "files.keep_days", 3650, v, err))
                    return false;
                c.files_keep_days = (int)v;
            }
        }
        if (YAML::Node t = root["turn"]) {
            if (t.IsScalar()) {
                c.turn.on = t.as<bool>();
            } else {
                if (!t.IsMap() || !check_keys(t, {"port", "relay_ports", "public_ip"}, "turn.", err))
                    return err.empty() ? (err = "turn: false, or a map", false) : false;
                if (t["port"] && !unsigned_of(t["port"], "turn.port", 65535, c.turn.port, err))
                    return false;
                if (t["public_ip"])
                    c.turn.public_ip = t["public_ip"].as<std::string>();
                if (t["relay_ports"]) {
                    std::string r = t["relay_ports"].as<std::string>();
                    unsigned a = 0, b = 0;
                    char dash = 0;
                    if (sscanf(r.c_str(), "%u%c%u", &a, &dash, &b) != 3 || dash != '-' || a == 0 || b < a || b > 65535 || b - a > 1000) {
                        err = "turn.relay_ports: a range like 49160-49199";
                        return false;
                    }
                    c.turn.relay_from = a, c.turn.relay_to = b;
                }
            }
        }
        if (YAML::Node t = root["trusted_proxies"]) {
            if (!t.IsSequence()) {
                err = "trusted_proxies: a list of addresses or ranges, like [127.0.0.1, 172.16.0.0/12]";
                return false;
            }
            for (const auto &n : t) {
                IpNet net;
                std::string text = n.as<std::string>();
                if (!parse_ipnet(text, net)) {
                    err = "trusted_proxies: \"" + text + "\" is not an address or a range like 172.16.0.0/12";
                    return false;
                }
                c.trusted_proxies.push_back(net);
            }
        }
    } catch (const std::exception &e) {
        err = path + ": " + e.what();
        return false;
    }
    if (c.snapshots.on() && !c.roles.node()) {
        err = "snapshots: there is nothing to take one of without the store or seed role (`roles`)";
        return false;
    }
    if (c.address.empty()) {
        err = "address: required (where others reach the Puddle, e.g. levee.example.org:443)";
        return false;
    }
    if (c.data_dir.empty()) {
        err = "data_dir: required";
        return false;
    }
    return true;
}

std::string address_with_port(const std::string &a)
{
    if (!a.empty() && a[0] == '[')
        return a.find("]:") != std::string::npos ? a : a + ":443";
    size_t colon = a.rfind(':');
    return colon != std::string::npos && a.find(':') == colon ? a : a + ":443";
}

std::string address_host(const std::string &a)
{
    if (!a.empty() && a[0] == '[') {
        size_t e = a.find(']');
        return e == std::string::npos ? a : a.substr(1, e - 1);
    }
    size_t colon = a.rfind(':');
    return colon != std::string::npos && a.find(':') == colon ? a.substr(0, colon) : a;
}

/* The address as 16 bytes; an IPv4 one, or one written as IPv6 but mapped (::ffff:1.2.3.4), as 4. */
static bool parse_ip(std::string_view text, unsigned char out[16], bool &v6)
{
    std::string t(text);
    if (t.size() > 2 && t.front() == '[' && t.back() == ']')
        t = t.substr(1, t.size() - 2);
    in_addr a4;
    if (inet_pton(AF_INET, t.c_str(), &a4) == 1) {
        memset(out, 0, 16);
        memcpy(out, &a4, 4);
        v6 = false;
        return true;
    }
    in6_addr a6;
    if (inet_pton(AF_INET6, t.c_str(), &a6) != 1)
        return false;
    static const unsigned char mapped[12] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
    if (!memcmp(&a6, mapped, 12)) {
        memset(out, 0, 16);
        memcpy(out, (const unsigned char *)&a6 + 12, 4);
        v6 = false;
        return true;
    }
    memcpy(out, &a6, 16);
    v6 = true;
    return true;
}

bool parse_ipnet(std::string_view text, IpNet &out)
{
    size_t slash = text.find('/');
    if (!parse_ip(text.substr(0, slash), out.addr, out.v6))
        return false;
    unsigned most = out.v6 ? 128 : 32;
    out.bits = most;
    if (slash != std::string_view::npos) {
        std::string_view b = text.substr(slash + 1);
        if (b.empty() || b.size() > 3)
            return false;
        unsigned n = 0;
        for (char ch : b) {
            if (ch < '0' || ch > '9')
                return false;
            n = n * 10 + unsigned(ch - '0');
        }
        if (n > most)
            return false;
        out.bits = n;
    }
    return true;
}

bool ipnet_contains(const IpNet &net, std::string_view ip)
{
    unsigned char a[16];
    bool v6 = false;
    if (!parse_ip(ip, a, v6) || v6 != net.v6)
        return false;
    unsigned whole = net.bits / 8, rest = net.bits % 8;
    if (memcmp(a, net.addr, whole))
        return false;
    if (rest) {
        unsigned char mask = (unsigned char)(0xff << (8 - rest));
        if ((a[whole] & mask) != (net.addr[whole] & mask))
            return false;
    }
    return true;
}

static bool trusted_one(const std::vector<IpNet> &trusted, std::string_view ip)
{
    for (const IpNet &n : trusted)
        if (ipnet_contains(n, ip))
            return true;
    return false;
}

static std::string_view trim(std::string_view s)
{
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t'))
        s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t'))
        s.remove_suffix(1);
    return s;
}

std::string client_address(const std::vector<IpNet> &trusted, std::string_view peer, std::string_view forwarded_for)
{
    if (trusted.empty() || !trusted_one(trusted, peer))
        return std::string(peer);
    std::string_view rest = forwarded_for, last(peer);
    while (!rest.empty()) {
        size_t comma = rest.rfind(',');
        std::string_view one = trim(comma == std::string_view::npos ? rest : rest.substr(comma + 1));
        rest = comma == std::string_view::npos ? std::string_view() : rest.substr(0, comma);
        unsigned char a[16];
        bool v6;
        if (!parse_ip(one, a, v6)) /* not an address (a port, "unknown", a typo): stop at the last one we could read */
            break;
        last = one;
        if (!trusted_one(trusted, one))
            break;
    }
    return std::string(last);
}

} // namespace levee
