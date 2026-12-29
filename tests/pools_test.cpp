/* Pools on whole Puddles: the address a seeding Puddle gives, and three real Puddles over HTTPS. The Pool library's own tests,
 * with many peers over a pretend network, are in the protocol repository (third_party/protocol/common/tests). */
#include "pool_sim.hpp"

#include "core/config.h"
#include "core/identity.h"
#include "core/levee.h"
#include "federation/keysync.h"
#include "http/client.h"
#include "platform/net.h"
#include "service/server.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#include <chrono>
#include <filesystem>
#include <thread>

static void seeding_address(void)
{
    Net net;
    std::vector<std::unique_ptr<End>> ends;
    auto a = sim(net, ends);
    puddle_config cfg{};
    snprintf(cfg.advertise, sizeof cfg.advertise, "%s", a->address.c_str());
    puddle_ctx ctx{};
    ctx.config = &cfg;
    ctx.storage = a->storage;
    ctx.pools = a->peer.get();
    puddle_sync_resume(&ctx);
    std::string pool = a->peer->create("Seeds"), quiet = a->peer->create("Quiet");
    CHECK(a->peer->seed(pool, a->address));
    auto check = [&](const std::string &expected) {
        char where[PUDDLE_ADDR_MAX];
        CHECK(puddle_my_address(&cfg, where, sizeof where) && where == expected);
        puddle_sync_resume(&ctx);
        CHECK(a->peer->with(pool, [&](Replica &r) { CHECK(r.state().members.at(a->signer.id).address == expected); }));
        CHECK(a->peer->with(quiet, [&](Replica &r) { CHECK(r.state().members.at(a->signer.id).address.empty()); }));
    };
    puddle_levee_state lv{};
    lv.joined = 1;
    CHECK(puddle_address_parse("relay.example:8443", &lv.address) == 0);
    CHECK(puddle_levee_save(ctx.storage, &lv) == 0);
    check(lv.address.address);
    lv.joined = 0;
    CHECK(puddle_levee_save(ctx.storage, &lv) == 0);
    check(a->address);
    snprintf(cfg.advertise, sizeof cfg.advertise, "new.example:8443");
    check(cfg.advertise);
    check(cfg.advertise); /* unchanged: no duplicate */
    cfg.advertise[0] = 0;
    snprintf(cfg.address, sizeof cfg.address, "0.0.0.0");
    puddle_sync_resume(&ctx); /* no usable address: do not turn seeding off */
    CHECK(a->peer->with(pool, [&](Replica &r) {
        CHECK(r.state().members.at(a->signer.id).address == "new.example:8443");
        std::vector<std::string> addresses;
        for (const Event *e : r.log(pool))
            if (e->type == "seeder.on")
                addresses.push_back(e->get("address"));
        CHECK(addresses == std::vector<std::string>({a->address, lv.address.address, a->address, "new.example:8443"}));
    }));
}

/* ---- three real Puddles ---- */

static std::string root;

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
        int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t l = sizeof a;
        bind(fd, (sockaddr *)&a, sizeof a);
        getsockname(fd, (sockaddr *)&a, &l);
        close(fd);
        cfg.port = ntohs(a.sin_port);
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
    ~Real() { down(); }
};

static bool eventually(const std::function<bool()> &f)
{
    for (int i = 0; i < 300; i++) {
        if (f())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

static void real_puddles(void)
{
    char tmp[] = "/tmp/puddle-pools-XXXXXX";
    root = mkdtemp(tmp);
    {
        Real a, b, c;
        CHECK(a.make("a") && b.make("b") && c.make("c"));
        std::string out, pool, link, channel;
        CHECK(a.api("POST", "/api/v1/pools/create", "{\"name\":\"X\",\"founders\":[\"nobody\"]}") == 400);
        {
            char other[PUDDLE_USER_ID_LEN + 1];
            puddle_identity_id(puddle_server_identity(b.srv), other);
            std::string made, id;
            CHECK(a.api("POST", "/api/v1/pools/create", std::string("{\"name\":\"Two\",\"founders\":[\"") + other + "\"]}", &made) == 200);
            CHECK(json_get(made, "id", &id));
            CHECK(a.api("GET", "/api/v1/pools/" + id, "", &made) == 200);
            std::string list;
            CHECK(json_get_raw(made, "founders", &list) && json_items(list).size() == 2 && list.find(other) != std::string::npos);
            CHECK(made.find("\"founder\":true") != std::string::npos);
        }
        /* Lagoons (ezp2p/lagoon has the tests against a running one): none yet, and only a lagoon:// link adds one */
        CHECK(a.api("GET", "/api/v1/lagoons", "", &out) == 200 && out == "{\"lagoons\":[]}");
        CHECK(a.api("POST", "/api/v1/lagoons/add", "{\"link\":\"pool://nope\"}", &out) == 400 && out.find("bad_link") != std::string::npos);
        /* the lagoon:// may be left off and no port means 443: nothing is there, so it is unreachable and not a bad link */
        puddle::pool::Key node{};
        char b32[60] = "";
        CHECK(pp_base32_encode(node.data(), node.size(), b32, sizeof b32));
        CHECK(a.api("POST", "/api/v1/lagoons/add",
                    "{\"link\":\"127.0.0.1?id=" + puddle::pool::node_id(node) + "&key=" + b32 + "&seal=" + b32 + "&code=00\"}",
                    &out) == 502 &&
              out.find("unreachable") != std::string::npos);
        CHECK(a.api("GET", "/api/v1/lagoons/" + std::string(52, 'a'), "", &out) == 404 && out.find("no_lagoon") != std::string::npos);
        CHECK(a.api("POST", "/api/v1/pools/create", "{\"name\":\"Real\"}", &out) == 200);
        CHECK(json_get(out, "id", &pool));
        std::string p = "/api/v1/pools/" + pool;
        CHECK(a.api("POST", p + "/invite", "{}") == 409);
        CHECK(a.api("POST", p + "/seed", "{\"on\":true,\"address\":\"" + a.address + "\"}") == 204);
        CHECK(a.api("GET", p, "", &out) == 200);
        std::string channels;
        CHECK(json_get_raw(out, "channels", &channels) && json_items(channels).size() == 1);
        CHECK(json_get(json_items(channels)[0], "id", &channel));
        std::string say = p + "/channels/" + channel + "/send", read = p + "/channels/" + channel + "/messages";
        CHECK(a.api("POST", say, "{\"body\":\"from a\"}") == 200);
        CHECK(a.api("POST", p + "/invite", "{}", &out) == 200);
        CHECK(json_get(out, "link", &link));

        CHECK(b.api("POST", "/api/v1/pools/join", "{\"link\":\"" + link + "\"}", &out) == 200);
        CHECK(b.api("GET", read, "", &out) == 200 && out.find("from a") != std::string::npos);
        CHECK(b.api("POST", p + "/seed", "{\"on\":true,\"address\":\"" + b.address + "\"}") == 204);
        CHECK(eventually([&] { return a.api("POST", p + "/invite", "{}", &out) == 200 && a.api("GET", p, "", &out) == 200 &&
                                      out.find("\"seeding\":true") != out.rfind("\"seeding\":true") &&
                                      out.find("\"auth\":false,\"banned\":false,\"seeding\":true") != std::string::npos; }));
        /* big enough that a page of them is more than a handler's buffer */
        std::string large(4000, 'z');
        for (int i = 0; i < 12; i++)
            CHECK(a.api("POST", say, "{\"body\":\"" + large + "\"}") == 200);

        CHECK(eventually([&] { return b.api("GET", read, "", &out) == 200 && out.size() > 12 * 4000; }));

        a.down();
        Link l;
        CHECK(parse_link(link, &l));
        /* A's invite, at B's door: B's id and keys in place of A's */
        {
            char id[PUDDLE_USER_ID_LEN + 1];
            puddle_identity *ident = puddle_server_identity(b.srv);
            puddle_identity_id(ident, id);
            l.seeder.id = id;
            puddle_identity_public(ident, l.seeder.sign.data(), l.seeder.seal.data(), NULL);
            l.seeder.address = b.address;
        }
        CHECK(c.api("POST", "/api/v1/pools/join", "{\"link\":\"" + format_link(l) + "\"}", &out) == 200);
        CHECK(eventually([&] { return c.api("GET", read, "", &out) == 200 && out.size() > 12 * 4000 && out.find("from a") != std::string::npos; }));
        CHECK(c.api("POST", say, "{\"body\":\"from c\"}") == 200);
        CHECK(eventually([&] { return b.api("GET", read, "", &out) == 200 && out.find("from c") != std::string::npos; }));

        /* a file from C, who doesn't seed: handed to B, opened there */
        std::string upload, file;
        CHECK(c.api("POST", "/api/v1/files/uploads/create", "{\"size\":11}", &out) == 201);
        CHECK(json_get(out, "upload", &upload));
        CHECK(c.api("POST", "/api/v1/files/uploads/" + upload + "/chunks/0", "hello pools") == 200);
        CHECK(c.api("POST", "/api/v1/files/uploads/" + upload + "/finish", "{}", &out) == 201);
        CHECK(json_get(out, "id", &file));
        CHECK(c.api("POST", say, "{\"files\":[{\"id\":\"" + file + "\",\"name\":\"a.txt\",\"mime\":\"text/plain\"}]}", &out) == 200);
        std::string message, blob, fetched;
        CHECK(json_get(out, "id", &message));
        CHECK(eventually([&] {
            size_t at;
            if (b.api("GET", read, "", &out) != 200 || (at = out.find("\"blob\":\"")) == std::string::npos)
                return false;
            blob = out.substr(at + 8, 64);
            return true;
        }));
        CHECK(eventually([&] {
            return b.api("POST", p + "/files/fetch", "{\"message\":\"" + message + "\",\"blob\":\"" + blob + "\"}", &out) == 200 &&
                   json_get(out, "file", &fetched);
        }));
        CHECK(fetched == file);
        CHECK(b.api("GET", "/api/v1/files/" + fetched + "/content", "", &out) == 200 && out == "hello pools");
        CHECK(b.api("POST", p + "/rename", "{\"name\":\"Renamed\"}") == 409); /* not an Auth Puddle */

        CHECK(a.up()); /* back again, from what it kept */
        CHECK(eventually([&] { return a.api("GET", read, "", &out) == 200 && out.find("from c") != std::string::npos &&
                                      out.find("from a") != std::string::npos; }));

        /* joining with an address and a passphrase, or a code that works once. Last: who leaves here
         * changes the Pool's key, which someone joining later with an earlier invite has to be granted by an admin */
        {
            Real d, e;
            CHECK(d.make("d") && e.make("e"));
            auto with = [&](Real &who, const std::string &phrase) {
                int st = who.api("POST", "/api/v1/invites/resolve", "{\"address\":\"" + a.address + "\",\"passphrase\":\"" + phrase + "\"}", &out);
                std::string invite;
                if (st != 200 || !json_get(out, "link", &invite))
                    return st;
                return who.api("POST", "/api/v1/pools/join", "{\"link\":\"" + invite + "\"}", &out);
            };
            CHECK(with(d, "purple ducks") == 409 && out.find("wrong_passphrase") != std::string::npos); /* none set yet */
            CHECK(a.api("POST", p + "/passphrase", "{\"passphrase\":\"purple ducks\"}") == 204);
            CHECK(a.api("GET", p, "", &out) == 200 && out.find("\"passphrase\":true") != std::string::npos);
            CHECK(with(d, "purple geese") == 409 && out.find("wrong_passphrase") != std::string::npos);
            CHECK(with(d, "  purple ducks ") == 200);
            CHECK(d.api("GET", read, "", &out) == 200 && out.find("from a") != std::string::npos);
            std::string code;
            CHECK(a.api("POST", p + "/passphrase", "{\"generate\":true}", &out) == 200);
            CHECK(json_get(out, "code", &code) && code.size() == 14);
            CHECK(with(e, code) == 200);
            CHECK(e.api("POST", p + "/leave", "{}") == 204);
            Real g;
            CHECK(g.make("g"));
            CHECK(with(g, code) == 409); /* used */
            CHECK(a.api("POST", p + "/passphrase", "{\"passphrase\":\"\"}") == 204);
            CHECK(with(g, "purple ducks") == 409);
            CHECK(g.api("POST", "/api/v1/invites/resolve", "{\"address\":\"127.0.0.1:1\",\"passphrase\":\"x\"}", &out) == 502);
            CHECK(b.api("POST", p + "/passphrase", "{\"generate\":true}") == 409); /* no admin of it */
        }
    }
    std::filesystem::remove_all(root);
}

int main(void)
{
    seeding_address();
    real_puddles();
    if (failures)
        fprintf(stderr, "%d failure(s)\n", failures);
    return failures != 0;
}
