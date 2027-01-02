/* leveed: the Levee service. Serves the protocol's spec/06 over HTTPS on one port, and the relay for calls on UDP, until it is
 * asked to stop (Ctrl-C or SIGTERM). Usage: leveed [-c levee.yaml] */

#include "bind.h"
#include "qr.h"
#include "config.h"
#include "util.h"
#include "levee.h"
#include "store.h"
#include "tls.h"
#include "turn.h"

#include <drogon/drogon.h>

#include "base/log.h"
#include "snapshot.h"

#include <atomic>
#include <chrono>
#include <thread>

#include <arpa/inet.h>
#include <netdb.h>

#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include <cstring>

using namespace levee;
using namespace drogon;

/* The IPv4 address relayed candidates name: turn.public_ip, or the address's host looked up. "" if neither gives one. */
static std::string public_ipv4(const Config &cfg)
{
    if (!cfg.turn.public_ip.empty())
        return cfg.turn.public_ip;
    std::string host = address_host(cfg.address);
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
        return "";
    char ip[INET_ADDRSTRLEN];
    inet_ntop(AF_INET, &((sockaddr_in *)res->ai_addr)->sin_addr, ip, sizeof ip);
    freeaddrinfo(res);
    return ip;
}

int main(int argc, char **argv)
{
    std::string path = "levee.yaml";
    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "-c") || !strcmp(argv[i], "--config")) && i + 1 < argc) {
            path = argv[++i];
        } else {
            fprintf(stderr, "usage: leveed [-c levee.yaml]\n");
            return 2;
        }
    }
    trantor::Logger::setOutputFunction([](const char *msg, uint64_t len) { fwrite(msg, 1, len, stdout); }, [] { fflush(stdout); });
    setvbuf(stdout, nullptr, _IOLBF, 0);
    Config cfg;
    Key key;
    Store store;
    std::string err;
    Unlock unlock; /* levee.key wrapped (store.h): its secret, or a passphrase typed at the terminal */
    if (!load_config(path, cfg, err) || !unlock_from_env(cfg.unlock_secret_file, key_wrapped(cfg.data_dir) && isatty(0), unlock, err) ||
        !load_or_create_key(cfg.data_dir, key, err, unlock) || !ensure_certificate(cfg.data_dir, err) ||
        !store.open(cfg.data_dir, err)) {
        fprintf(stderr, "leveed: %s\n", err.c_str());
        return 1;
    }
    /* what it does besides relaying has a folder of its own (node.h) */
    std::unique_ptr<node::Home> home;
    if (cfg.roles.node()) {
        home = std::make_unique<node::Home>();
        if (!home->open(cfg.data_dir, err, true)) {
            fprintf(stderr, "leveed: %s\n", err.c_str());
            return 1;
        }
    }
    /* before anyone has bound it there is a link waiting, printed here (a join link also in <data_dir>/join-link) */
    std::string join;
    const bool never_joined = cfg.roles.relay && !store.join().ever && store.join().puddle.empty();
    if (never_joined) {
        if (!open_join_token(store.join(), cfg.join_token, cfg.join_expiry_hours, wall_ms(), false, err) || !store.save_join()) {
            fprintf(stderr, "leveed: could not make the join link %s\n", err.c_str());
            return 1;
        }
        join = join_link(cfg.data_dir, cfg.address, key, store.join().token);
    }
    if (never_joined || (home && node::owner(home->st).id.empty())) {
        const std::string link = bind_link(cfg, join, home.get());
        printf("No Puddle has bound this Levee yet. Give yours this link (good once):\n%s\n", link.c_str());
        print_qr(stdout, link);
    }

    Levee lv(cfg, key, store, app().getLoop());

    std::unique_ptr<node::Node> nd;
    std::atomic<bool> stopping{ false };
    std::thread tick;
    if (home) {
        nd = std::make_unique<node::Node>(cfg, home->dir, home->key, home->store, home->st);
        if (cfg.roles.relay)
            nd->set_relay_link([&lv, &cfg, &home] {
                const std::string j = lv.relay_link();
                return j.empty() ? j : bind_link(cfg, j, home.get());
            });
        if (const char *level = getenv("LEVEE_LOG"))
            if (!strcmp(level, "debug"))
                puddle_log_set_level(PUDDLE_LOG_DEBUG);
    }

    std::unique_ptr<Turn> turn;
    if (cfg.turn.on && cfg.roles.relay) {
        TurnSettings ts;
        ts.bind = cfg.listen == "0.0.0.0" || cfg.listen == "::" ? "" : cfg.listen;
        ts.port = cfg.turn.port;
        ts.relay_from = cfg.turn.relay_from;
        ts.relay_to = cfg.turn.relay_to;
        ts.public_ip = public_ipv4(cfg);
        ts.realm = key.id;
        if (ts.public_ip.empty()) {
            LOG_WARN << "no relay for calls: set turn.public_ip (the address's host has no IPv4 address)";
        } else {
            turn = std::make_unique<Turn>(ts);
            if (!turn->start(err)) {
                fprintf(stderr, "leveed: %s\n", err.c_str());
                return 1;
            }
            turn->set_credentials(store.join().turn_user, store.join().turn_pass);
            lv.set_turn(turn.get());
        }
    }

    /* every request goes to the Levee, whatever its path and method, so nothing is answered differently from an unknown path */
    app().registerHandlerViaRegex(
        "/.*",
        [&lv, &nd, &cfg](const HttpRequestPtr &req, std::function<void(const HttpResponsePtr &)> &&cb) {
            if (nd) {
                node::Request r;
                r.method = req->method() == Get ? "GET" : req->method() == Post ? "POST" : "";
                r.path = req->path();
                r.target = req->query().empty() ? r.path : r.path + "?" + req->query();
                r.signature = req->getHeader("x-puddle-signature");
                r.seal = req->getHeader("x-puddle-seal");
                if (r.path.compare(0, 11, "/lagoon/v1/") == 0 || r.path.compare(0, 9, "/pool/v1/") == 0) {
                    r.body = std::string(req->body());
                    if (nd->mine(r)) {
                        if (r.body.size() > (2u << 20))
                            return cb(Levee::not_found());
                        node::Answer a = nd->respond(r);
                        if (a.type.empty())
                            return cb(Levee::not_found());
                        auto out = HttpResponse::newHttpResponse();
                        out->setStatusCode((HttpStatusCode)a.status);
                        out->setContentTypeString(a.type);
                        out->addHeader("X-Puddle-Receipt", a.receipt);
                        out->setBody(std::move(a.body));
                        return cb(out);
                    }
                }
            }
            if (!cfg.roles.relay)
                return cb(Levee::not_found());
            lv.handle(req, std::move(cb));
        },
        {Get, Post, Put, Delete, Patch, Options, Head});
    app().setCustom404Page(Levee::not_found(), false);
    auto stop = [&lv, &turn] {
        LOG_INFO << "stopping";
        lv.stop();
        if (turn)
            turn->stop();
        app().getLoop()->runAfter(0.3, [] { app().quit(); });
    };
    app()
        .setLogLevel(getenv("LEVEE_LOG") && !strcmp(getenv("LEVEE_LOG"), "debug") ? trantor::Logger::kDebug : trantor::Logger::kInfo)
        .addListener(cfg.listen, (uint16_t)cfg.port, true, cfg.data_dir + "/cert.pem", cfg.data_dir + "/key.pem")
        .setThreadNum(cfg.threads)
        .enableServerHeader(false)
        .enableDateHeader(false)
        .setClientMaxBodySize(40 << 20)
        .setClientMaxMemoryBodySize(40 << 20)
        .setIdleConnectionTimeout(120)
        .setTermSignalHandler(stop)
        .setIntSignalHandler(stop);
    app().getLoop()->runEvery(1.0, [&lv] { lv.tick(); });
    app().getLoop()->queueInLoop([&] {
        LOG_INFO << "Levee " << key.id << " for " << (store.join().puddle.empty() ? std::string("no Puddle yet") : "the Puddle " + store.join().puddle)
                 << ", listening on " << cfg.listen << ":" << cfg.port << " (TCP), reached at " << address_with_port(cfg.address);
        if (turn)
            LOG_INFO << "relay for calls on UDP " << turn->port() << ", relaying from " << cfg.turn.relay_from << "-" << cfg.turn.relay_to;
    });
    if (nd)
        tick = std::thread([&nd, &stopping] {
            while (!stopping) {
                nd->tick();
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
        });
    /* snapshots take as long as they take: on a thread of their own */
    std::thread snapshots;
    if (cfg.snapshots.on())
        snapshots = std::thread([&cfg, &stopping] {
            for (int i = 0; !stopping; i++) {
                if (i % 120 == 0) /* about once a minute */
                    snapshot_tick(cfg, wall_ms());
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }
        });
    app().run();
    stopping = true;
    if (snapshots.joinable())
        snapshots.join();
    if (tick.joinable())
        tick.join();
    return 0;
}
