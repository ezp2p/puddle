/* A Lagoon against real Puddles over HTTPS on this computer. */
#include "server.h"

#include "base/log.h"
#include "core/config.h"
#include "core/context.h"
#include "core/identity.h"
#include "core/link.h"
#include "http/client.h"
#include "service/server.h"
#ifdef PUDDLE_HAVE_CALLS
#include "federation/calls.h"
#include <map>
#include <mutex>
#endif

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <thread>

using puddle::pool::b64;
using puddle::pool::json_get;
using puddle::pool::json_get_int;
using puddle::pool::json_get_raw;
using puddle::pool::json_items;
using puddle::pool::json_str;
using puddle::pool::Peer;

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static std::string root;

static uint16_t free_port()
{
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t l = sizeof a;
    bind(fd, (sockaddr *)&a, sizeof a);
    getsockname(fd, (sockaddr *)&a, &l);
    close(fd);
    return ntohs(a.sin_port);
}

static bool eventually(const std::function<bool()> &f)
{
    for (int i = 0; i < 600; i++) {
        if (f())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

/* ---- a Lagoon ---- */

struct Lagoon {
    lagoon::Config cfg;
    lagoon::NodeKey key;
    puddle_storage *st = nullptr;
    puddle_store *store = nullptr;
    std::unique_ptr<lagoon::Node> node;
    std::unique_ptr<lagoon::Server> server;

    bool up()
    {
        char why[300] = "";
        std::string err;
        st = puddle_storage_open_files(cfg.data_dir.c_str(), why, sizeof why);
        if (!st || !lagoon::node_key(st, &key) || !(store = puddle_store_open_with(st, cfg.data_dir.c_str(), why, sizeof why)))
            return false;
        node = std::make_unique<lagoon::Node>(cfg, key, store, st);
        server = std::make_unique<lagoon::Server>(*node);
        if (!server->start(cfg, &err)) {
            fprintf(stderr, "%s\n", err.c_str());
            return false;
        }
        return true;
    }
    void down()
    {
        server.reset();
        node.reset();
        if (store)
            puddle_store_close(store);
        if (st)
            puddle_storage_close(st);
        store = nullptr;
        st = nullptr;
    }
    bool make(const std::string &name)
    {
        cfg.listen = "127.0.0.1";
        cfg.port = free_port();
        cfg.address = "127.0.0.1:" + std::to_string(cfg.port);
        cfg.data_dir = root + "/" + name;
        mkdir(cfg.data_dir.c_str(), 0700);
        return up();
    }
    ~Lagoon() { down(); }
};

/* ---- a Puddle ---- */

struct Real {
    puddle_config cfg{};
    puddle_server *srv = nullptr;
    std::thread th;
    std::string address;

    bool up()
    {
        char err[300];
        srv = puddle_server_create(&cfg, err, sizeof err);
        if (!srv) {
            fprintf(stderr, "%s\n", err);
            return false;
        }
        th = std::thread([s = srv] { puddle_server_run(s); });
        return true;
    }
    void down()
    {
        if (!srv)
            return;
        puddle_server_stop(srv);
        th.join();
        puddle_server_destroy(srv);
        srv = nullptr;
    }
    bool make(const std::string &name)
    {
        cfg.port = free_port();
        snprintf(cfg.dir, sizeof cfg.dir, "%s/%s", root.c_str(), name.c_str());
        snprintf(cfg.data_dir, sizeof cfg.data_dir, "%s/%s/data", root.c_str(), name.c_str());
        snprintf(cfg.address, sizeof cfg.address, "127.0.0.1");
        address = "127.0.0.1:" + std::to_string(cfg.port);
        mkdir(cfg.dir, 0700);
        char phrase[200], err[300];
        puddle_identity *id = puddle_identity_create(cfg.data_dir, phrase, err, sizeof err);
        if (!id)
            return false;
        puddle_identity_close(id);
        puddle_identity_confirm(cfg.data_dir);
        return up();
    }
    int api(const std::string &method, const std::string &target, const std::string &body, std::string *out = nullptr)
    {
        puddle_net_reply r = {};
        puddle_owner_request(&cfg, method.c_str(), target.c_str(), body.empty() ? NULL : body.c_str(), &r);
        if (out)
            out->assign(r.body ? r.body : "", r.body ? r.body_len : 0);
        int st = r.status;
        puddle_net_reply_free(&r);
        return st;
    }
    /* what a Puddle's owner side does: a signed, sealed request to the Lagoon */
    int lagoon(Lagoon &l, const std::string &method, const std::string &path, const std::string &body, std::string *out = nullptr)
    {
        puddle_address a;
        puddle_address_parse(l.cfg.address.c_str(), &a);
        puddle_net_opts o = {};
        o.peer_pub = l.key.sign.data();
        o.seal_pub = l.key.seal.data();
        o.direct = 1;
        o.max_body = 1024 * 1024;
        puddle_net_reply r = {};
        puddle_net_request(&a, method.c_str(), ("/lagoon/v1/" + path).c_str(), body.empty() ? NULL : body.data(), body.size(),
                           puddle_server_identity(srv), l.key.id.c_str(), &o, &r);
        int status = r.result == PUDDLE_NET_OK ? r.status : 0;
        if (out)
            out->assign(r.body ? r.body : "", r.body ? r.body_len : 0);
        puddle_net_reply_free(&r);
        return status;
    }
    std::string chain()
    {
        size_t n = 0;
        char *text = puddle_identity_chain(puddle_server_identity(srv), &n);
        std::string out(text, n);
        free(text);
        return out;
    }
    Peer &pools() { return *(Peer *)puddle_server_context(srv)->pools; }
    std::string as_seeder()
    {
        char id[PUDDLE_USER_ID_LEN + 1];
        unsigned char sign[32], seal[32];
        puddle_identity_id(puddle_server_identity(srv), id);
        puddle_identity_public(puddle_server_identity(srv), sign, seal, NULL);
        return std::string("{\"id\":\"") + id + "\",\"address\":\"" + address + "\",\"sign\":\"" + b64(sign, 32) +
               "\",\"seal\":\"" + b64(seal, 32) + "\"}";
    }
    ~Real() { down(); }
};

static std::string code_of(const std::string &link)
{
    return link.substr(link.find("&code=") + 6);
}

static int claim(Real &who, Lagoon &l, const std::string &code)
{
    return who.lagoon(l, "POST", "claim", "{\"chain\":" + json_str(who.chain()) + ",\"code\":\"" + code + "\"}");
}

static bool add_node(Real &a, const std::string &pool, Lagoon &l)
{
    return a.api("POST", "/api/v1/pools/" + pool + "/nodes/add",
                 "{\"key\":\"" + b64(l.key.sign.data(), 32) + "\",\"seal\":\"" + b64(l.key.seal.data(), 32) + "\",\"address\":\"" +
                     l.cfg.address + "\"}") == 200;
}

static bool reads(Real &who, const std::string &pool, const std::string &channel, const std::string &words)
{
    std::string out;
    return who.api("GET", "/api/v1/pools/" + pool + "/channels/" + channel + "/messages", "", &out) == 200 &&
           out.find(words) != std::string::npos;
}

static std::string first_channel(Real &a, const std::string &pool)
{
    std::string out, channels, id;
    a.api("GET", "/api/v1/pools/" + pool, "", &out);
    if (json_get_raw(out, "channels", &channels) && !json_items(channels).empty())
        json_get(json_items(channels)[0], "id", &id);
    return id;
}

/* what a Lagoon says it holds of a Pool, by name of the number */
static int64_t held(Real &a, Lagoon &l, const std::string &pool, const char *what)
{
    std::string out, list;
    int64_t n = -1;
    if (a.lagoon(l, "GET", "status", "", &out) == 200 && json_get_raw(out, "pools", &list))
        for (const std::string &p : json_items(list)) {
            std::string id;
            if (json_get(p, "pool", &id) && id == pool)
                json_get_int(p, what, &n);
        }
    return n;
}

static void with_puddles()
{
    Real a, b, stranger;
    Lagoon l;
    CHECK(l.make("lagoon") && a.make("a") && b.make("b") && stranger.make("s"));
    std::string out;

    /* registering: the code from the link, once */
    std::string link = lagoon::make_link(l.st, l.key, l.cfg.address);
    CHECK(link.rfind("lagoon://" + l.cfg.address + "?id=" + l.key.id + "&", 0) == 0);
    CHECK(a.lagoon(l, "GET", "status", "") != 200);
    CHECK(claim(a, l, "0123456789abcdef0123456789abcdef") != 200);
    CHECK(claim(a, l, code_of(link)) == 200);
    CHECK(claim(stranger, l, code_of(link)) != 200);
    CHECK(stranger.lagoon(l, "GET", "status", "") != 200);
    CHECK(stranger.lagoon(l, "POST", "release", "{}") != 200);
    CHECK(claim(a, l, "") == 200); /* the owner again, with their chain alone */
    CHECK(a.lagoon(l, "GET", "status", "", &out) == 200 && out.find("\"pools\":[]") != std::string::npos);

    /* a Pool assigned to it */
    std::string pool, invite;
    CHECK(a.api("POST", "/api/v1/pools/create", "{\"name\":\"Lake\"}", &out) == 200 && json_get(out, "id", &pool));
    std::string p = "/api/v1/pools/" + pool, channel = first_channel(a, pool), say = p + "/channels/" + channel + "/send";
    CHECK(a.api("POST", p + "/seed", "{\"on\":true,\"address\":\"" + a.address + "\"}") == 204);
    CHECK(a.api("POST", say, "{\"body\":\"before the lagoon\"}") == 200);
    CHECK(add_node(a, pool, l));
    CHECK(a.lagoon(l, "POST", "pools/add", "{\"pool\":\"" + pool + "\",\"seeder\":" + a.as_seeder() + "}") == 200);
    CHECK(eventually([&] { return held(a, l, pool, "events") >= 4; })); /* made, a channel, a node, a message */

    CHECK(a.api("POST", p + "/invite", "{}", &out) == 200 && json_get(out, "link", &invite));
    CHECK(b.api("POST", "/api/v1/pools/join", "{\"link\":\"" + invite + "\"}") == 200);
    CHECK(eventually([&] { return reads(b, pool, channel, "before the lagoon"); }));

    /* a file from B, who doesn't seed, and then words while A is away: the Lagoon has both for A */
    std::string upload, file;
    CHECK(b.api("POST", "/api/v1/files/uploads/create", "{\"size\":11}", &out) == 201 && json_get(out, "upload", &upload));
    CHECK(b.api("POST", "/api/v1/files/uploads/" + upload + "/chunks/0", "hello pools") == 200);
    CHECK(b.api("POST", "/api/v1/files/uploads/" + upload + "/finish", "{}", &out) == 201 && json_get(out, "id", &file));
    /* (the Lagoon hears of B's joining from A, which gossips it: without that B would be a stranger to it) */
    CHECK(eventually([&] {
        bool knows = false;
        l.node->peer().with(pool, [&](puddle::pool::Replica &r) { knows = r.state().members.size() == 2; });
        return knows;
    }));
    a.down();
    CHECK(b.api("POST", say, "{\"files\":[{\"id\":\"" + file + "\",\"name\":\"a.txt\",\"mime\":\"text/plain\"}]}") == 200);
    CHECK(b.api("POST", say, "{\"body\":\"while a is away\"}") == 200);
    /* B's words and file reach the Lagoon with A gone */
    CHECK(eventually([&] {
        size_t words = 0, files = 0;
        l.node->peer().with(pool, [&](puddle::pool::Replica &r) {
            words = r.log(channel).size();
            for (const auto &[blob, ref] : r.blobs())
                files += l.node->peer().have_file(pool, blob);
        });
        return words == 3 && files == 1;
    }));
    b.down();
    CHECK(a.up());
    CHECK(eventually([&] { return reads(a, pool, channel, "while a is away"); }));
    CHECK(eventually([&] { return held(a, l, pool, "files_here") == 1; }));

    /* it can't read any of it */
    l.node->peer().with(pool, [&](puddle::pool::Replica &r) {
        CHECK(l.node->peer().name(pool, r.state().name).empty());
        for (const puddle::pool::Event *e : r.log(channel)) {
            puddle::pool::Content c;
            CHECK(!l.node->peer().read(pool, *e, &c));
        }
    });

    /* what it kept is there after a restart */
    int64_t events = held(a, l, pool, "events");
    l.down();
    CHECK(l.up());
    CHECK(held(a, l, pool, "events") == events);

    /* a Puddle that no one can call hands the admin log over itself, and pushes the rest */
    std::string hidden;
    CHECK(a.api("POST", "/api/v1/pools/create", "{\"name\":\"Hidden\"}", &out) == 200 && json_get(out, "id", &hidden));
    std::string hc = first_channel(a, hidden);
    CHECK(add_node(a, hidden, l));
    std::string items;
    a.pools().with(hidden, [&](puddle::pool::Replica &r) {
        for (const puddle::pool::Event *e : r.log(hidden))
            items += (items.empty() ? "" : ",") + ("{\"event\":" + e->text + ",\"sig\":" + json_str(e->sig) + "}");
    });
    CHECK(a.lagoon(l, "POST", "pools/add", "{\"pool\":\"" + hidden + "\",\"events\":[" + items + "]}") == 200);
    CHECK(a.api("POST", "/api/v1/pools/" + hidden + "/channels/" + hc + "/send", "{\"body\":\"pushed\"}") == 200);
    CHECK(eventually([&] { return held(a, l, hidden, "events") >= 4; }));

    /* taken off again, and given up */
    CHECK(a.lagoon(l, "POST", "pools/remove", "{\"pool\":\"" + hidden + "\"}") == 200);
    CHECK(held(a, l, hidden, "events") == -1);
    CHECK(a.lagoon(l, "POST", "release", "{}") == 200);
    CHECK(a.lagoon(l, "GET", "status", "") != 200);
    CHECK(l.node->peer().pools().empty());
    CHECK(claim(stranger, l, code_of(link)) != 200); /* the old code is spent */
    CHECK(claim(stranger, l, code_of(lagoon::make_link(l.st, l.key, l.cfg.address))) == 200);
}

/* ---- voice rooms: two real Puddles talking on a Lagoon, with the Pool's sealing ---- */

#ifdef PUDDLE_HAVE_CALLS
struct Heard {
    std::mutex mu;
    std::map<std::string, int> from; /* member -> frames that opened to what was said */
    int of(const std::string &who)
    {
        std::lock_guard<std::mutex> g(mu);
        return from.count(who) ? from[who] : 0;
    }
};

static void on_frame(void *user, const char *, const char *from, const unsigned char *frame, size_t len, uint32_t)
{
    auto *h = static_cast<Heard *>(user);
    if (len != 60 || frame[0] != 'V')
        return;
    std::lock_guard<std::mutex> g(h->mu);
    h->from[from]++;
}

static void say(Real &who, int n)
{
    for (int k = 0; k < n; k++) {
        unsigned char f[60] = { 'V', (unsigned char)k };
        puddle_voice_send_audio(puddle_server_calls(who.srv), f, sizeof f);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

static std::string id_of(Real &who)
{
    char id[PUDDLE_USER_ID_LEN + 1];
    puddle_identity_id(puddle_server_identity(who.srv), id);
    return id;
}

static bool in_voice(Real &who)
{
    std::string out;
    return who.api("GET", "/api/v1/voice", "", &out) == 200 && out.find("\"state\":\"active\"") != std::string::npos;
}

static void voice()
{
    Real a, b;
    Lagoon l;
    l.cfg.voice = true;
    l.cfg.location = "AU-QLD";
    CHECK(l.make("voice-lagoon") && a.make("va") && b.make("vb"));
    Heard at_a, at_b;
    /* (a Puddle's calls start with its running, a moment after it is made) */
    CHECK(eventually([&] { return puddle_server_calls(a.srv) && puddle_server_calls(b.srv); }));
    puddle_calls_on_audio(puddle_server_calls(a.srv), on_frame, &at_a);
    puddle_calls_on_audio(puddle_server_calls(b.srv), on_frame, &at_b);

    /* registered and put in a Pool as Settings does it: listed as a seed node and as a voice server, where it says it is */
    std::string out, id, pool, invite, voice_channel;
    CHECK(a.api("POST", "/api/v1/lagoons/add", "{\"link\":\"" + lagoon::make_link(l.st, l.key, l.cfg.address) + "\"}", &out) == 200 &&
          json_get(out, "id", &id));
    CHECK(a.api("POST", "/api/v1/pools/create", "{\"name\":\"Talk\"}", &out) == 200 && json_get(out, "id", &pool));
    const std::string p = "/api/v1/pools/" + pool;
    CHECK(a.api("POST", p + "/seed", "{\"on\":true,\"address\":\"" + a.address + "\"}") == 204);
    CHECK(a.api("POST", "/api/v1/lagoons/" + id + "/pools/add", "{\"pool\":\"" + pool + "\"}") == 204);
    CHECK(a.api("GET", p, "", &out) == 200 && out.find("\"location\":\"AU-QLD\"") != std::string::npos);

    /* a voice channel, for any server in Australia */
    CHECK(a.api("POST", p + "/channels/create", "{\"name\":\"room\",\"voice\":\"AU\"}") == 204);
    std::string channels;
    CHECK(a.api("GET", p, "", &out) == 200 && json_get_raw(out, "channels", &channels));
    for (const std::string &c : json_items(channels)) {
        std::string kind;
        if (json_get(c, "kind", &kind) && kind == "voice")
            json_get(c, "id", &voice_channel);
    }
    CHECK(!voice_channel.empty());
    const std::string join = p + "/channels/" + voice_channel + "/voice/join";

    CHECK(a.api("POST", p + "/invite", "{}", &out) == 200 && json_get(out, "link", &invite));
    CHECK(b.api("POST", "/api/v1/pools/join", "{\"link\":\"" + invite + "\"}") == 200);
    CHECK(eventually([&] {
        return b.api("GET", p, "", &out) == 200 && out.find(voice_channel) != std::string::npos &&
               out.find("AU-QLD") != std::string::npos;
    }));

    /* (the voice server may not have heard of the channel yet) */
    CHECK(eventually([&] { return a.api("POST", join, "{}") == 200; }));
    CHECK(eventually([&] { return in_voice(a); }));
    /* (nor of B, whom it hears of from A) */
    CHECK(eventually([&] { return b.api("POST", join, "{}", &out) == 200; }));
    CHECK(eventually([&] { return in_voice(b); }));
    CHECK(eventually([&] {
        say(a, 5);
        say(b, 5);
        return at_a.of(id_of(b)) >= 3 && at_b.of(id_of(a)) >= 3;
    }));
    CHECK(eventually([&] {
        return a.api("GET", p + "/voice", "", &out) == 200 && out.find(id_of(b)) != std::string::npos;
    }));

    /* removed from the Pool: out of the room, and not let back */
    CHECK(a.api("POST", p + "/members/" + id_of(b) + "/remove", "{}") == 204);
    CHECK(eventually([&] { return !in_voice(b); }));
    CHECK(b.api("POST", join, "{}") != 200);

    /* a choice no listed server matches */
    CHECK(a.api("POST", "/api/v1/voice/leave", "{}") < 300);
    CHECK(a.api("POST", p + "/channels/" + voice_channel + "/voice", "{\"voice\":\"NZ\"}") == 204);
    CHECK(a.api("POST", join, "{}", &out) != 200 && out.find("no_server") != std::string::npos);
}
#else
static void voice()
{
    printf("voice: skipped (built without calls)\n");
}
#endif

/* ---- upgrades: a data folder written by an earlier build still opens ----
 *
 * tests/fixtures/<name> is a data folder as some build left it, with expected.txt: what that build saw in it. They are never
 * rewritten: a change of format adds one, made with `lagoon_test --write-fixture tests/fixtures/<name>`. */

static std::string seen_in(const std::string &dir)
{
    char why[300] = "";
    std::string out;
    puddle_storage *st = puddle_storage_open_files(dir.c_str(), why, sizeof why);
    puddle_store *store = puddle_store_open_with(st, dir.c_str(), why, sizeof why);
    lagoon::NodeKey key;
    if (st && store && lagoon::node_key(st, &key)) {
        lagoon::Config cfg;
        cfg.data_dir = dir;
        lagoon::Node node(cfg, key, store, st);
        out = "node " + key.id + "\nowner " + lagoon::owner(st).id + "\n";
        for (const std::string &pool : node.peer().pools())
            node.peer().with(pool, [&](puddle::pool::Replica &r) {
                size_t events = 0;
                for (const std::string &log : r.logs())
                    events += r.log(log).size();
                out += "pool " + pool + " members " + std::to_string(r.state().members.size()) + " nodes " +
                       std::to_string(r.state().nodes.size()) + " events " + std::to_string(events) + "\n";
            });
    }
    puddle_store_close(store);
    puddle_storage_close(st);
    return out;
}

static void write_fixture(const std::string &to)
{
    std::filesystem::create_directories(to);
    {
        Real a;
        Lagoon l;
        l.cfg.listen = "127.0.0.1";
        l.cfg.port = free_port();
        l.cfg.address = "127.0.0.1:" + std::to_string(l.cfg.port);
        l.cfg.data_dir = to;
        CHECK(l.up() && a.make("fixture-a"));
        std::string out, pool;
        CHECK(claim(a, l, code_of(lagoon::make_link(l.st, l.key, l.cfg.address))) == 200);
        CHECK(a.api("POST", "/api/v1/pools/create", "{\"name\":\"Kept\"}", &out) == 200 && json_get(out, "id", &pool));
        std::string channel = first_channel(a, pool);
        CHECK(a.api("POST", "/api/v1/pools/" + pool + "/seed", "{\"on\":true,\"address\":\"" + a.address + "\"}") == 204);
        CHECK(a.api("POST", "/api/v1/pools/" + pool + "/channels/" + channel + "/send", "{\"body\":\"kept\"}") == 200);
        CHECK(add_node(a, pool, l));
        CHECK(a.lagoon(l, "POST", "pools/add", "{\"pool\":\"" + pool + "\",\"seeder\":" + a.as_seeder() + "}") == 200);
        CHECK(eventually([&] { return held(a, l, pool, "events") >= 5; }));
    }
    std::string seen = seen_in(to);
    std::ofstream(to + "/expected.txt") << seen;
    for (const char *f : { "cert.pem", "key.pem", ".lock" })
        std::filesystem::remove(to + "/" + f);
}

static void upgrades()
{
    int found = 0;
    for (const auto &entry : std::filesystem::directory_iterator(LAGOON_FIXTURES)) {
        std::string dir = root + "/old-" + std::to_string(found++);
        std::filesystem::copy(entry.path(), dir, std::filesystem::copy_options::recursive);
        std::ifstream in(dir + "/expected.txt");
        std::string expected((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        std::string seen = seen_in(dir);
        CHECK(!expected.empty() && seen == expected);
        if (seen != expected)
            fprintf(stderr, "%s reads as:\n%s", entry.path().c_str(), seen.c_str());
    }
    CHECK(found > 0);
}

/* 443 unless told, and an address needs no port then */
static void settings()
{
    lagoon::Config c;
    std::string err;
    setenv("LAGOON_ADDRESS", "lagoon.example.org", 1);
    CHECK(lagoon::load_config("", &c, &err) && c.port == 443 && c.address == "lagoon.example.org");
    setenv("LAGOON_PORT", "9000", 1);
    c = {};
    CHECK(lagoon::load_config("", &c, &err) && c.address == "lagoon.example.org:9000");
    unsetenv("LAGOON_ADDRESS");
    unsetenv("LAGOON_PORT");
}

int main(int argc, char **argv)
{
    if (getenv("LAGOON_TEST_DEBUG"))
        puddle_log_set_level(PUDDLE_LOG_DEBUG);
    char tmp[] = "/tmp/lagoon-test-XXXXXX";
    root = mkdtemp(tmp);
    if (argc == 3 && std::string(argv[1]) == "--write-fixture") {
        write_fixture(argv[2]);
    } else {
        settings();
        upgrades();
        with_puddles();
        voice();
    }
    std::filesystem::remove_all(root);
    if (failures)
        fprintf(stderr, "%d failure(s)\n", failures);
    return failures != 0;
}
