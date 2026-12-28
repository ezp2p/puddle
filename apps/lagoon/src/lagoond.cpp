/* lagoond: a Lagoon, the dedicated seed for Pools. Logs to stderr. */
#include "server.h"

#include "base/log.h"
#include "platform/process.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <thread>

static puddle_waker g_stop;

static void on_stop(void)
{
    puddle_waker_wake(&g_stop); /* safe in a signal handler */
}

static int usage(FILE *out)
{
    fprintf(out, "usage: lagoond [-c|--config FILE] [--link | --release | --status]\n"
                 "\n"
                 "  With no command, run the Lagoon. The others work on its data folder, also while it runs:\n"
                 "  --link     a new lagoon:// link to register it with your Puddle. It works once; an older one stops working.\n"
                 "  --release  forget which Puddle owns it, so another can register it. The Pools it holds are kept.\n"
                 "  --status   which Puddle owns it, and its id\n"
                 "\n"
                 "Settings (lagoon.yaml, or the environment): listen (LAGOON_LISTEN, default ::), port (LAGOON_PORT, 8450),\n"
                 "address (LAGOON_ADDRESS: host:port as others reach it), data_dir (LAGOON_DATA).\n");
    return out == stderr ? 2 : 0;
}

int main(int argc, char **argv)
{
    std::string file, command;
    for (int i = 1; i < argc; i++) {
        std::string a = argv[i];
        if ((a == "-c" || a == "--config") && i + 1 < argc)
            file = argv[++i];
        else if (command.empty() && (a == "--link" || a == "--release" || a == "--status"))
            command = a;
        else
            return usage(a == "-h" || a == "--help" ? stdout : stderr);
    }
    lagoon::Config cfg;
    std::string err;
    if (!lagoon::load_config(file, &cfg, &err)) {
        fprintf(stderr, "lagoond: %s\n", err.c_str());
        return 1;
    }
    if (const char *level = getenv("LAGOON_LOG")) {
        puddle_log_level l;
        if (puddle_log_level_parse(level, &l) == 0)
            puddle_log_set_level(l);
    }
    std::error_code ec;
    if (std::filesystem::create_directories(cfg.data_dir, ec))
        std::filesystem::permissions(cfg.data_dir, std::filesystem::perms::owner_all, ec);
    char why[300] = "";
    puddle_storage *st = puddle_storage_open_files(cfg.data_dir.c_str(), why, sizeof why);
    lagoon::NodeKey key;
    if (!st || !lagoon::node_key(st, &key)) {
        fprintf(stderr, "lagoond: %s\n", st ? "cannot read or make the node's key" : why);
        return 1;
    }

    if (!command.empty()) {
        int rc = 0;
        if (command == "--link") {
            std::string link = lagoon::owner(st).id.empty() ? lagoon::make_link(st, key, cfg.address) : "";
            if (!link.empty())
                printf("%s\n", link.c_str());
            else {
                fprintf(stderr, "lagoond: %s\n",
                        !lagoon::owner(st).id.empty() ? "a Puddle owns this Lagoon already (--release to let another)"
                        : cfg.address.empty()         ? "set address (or LAGOON_ADDRESS): how others reach this Lagoon"
                                                      : "cannot keep the code");
                rc = 1;
            }
        } else if (command == "--release") {
            rc = lagoon::release(st) ? 0 : 1;
        } else {
            std::string by = lagoon::owner(st).id;
            printf("id:    %s\nowner: %s\n", key.id.c_str(), by.empty() ? "none (--link to register it)" : by.c_str());
        }
        puddle_storage_close(st);
        return rc;
    }

    if (cfg.address.empty()) {
        fprintf(stderr, "lagoond: set address (or LAGOON_ADDRESS): how others reach this Lagoon\n");
        return 1;
    }
    puddle_store *store = puddle_store_open_with(st, cfg.data_dir.c_str(), why, sizeof why);
    if (!store) {
        fprintf(stderr, "lagoond: %s\n", why);
        return 1;
    }
    int rc = 0;
    {
        lagoon::Node node(cfg, key, store, st);
        lagoon::Server server(node);
        puddle_ignore_broken_pipe();
        if (puddle_waker_open(&g_stop) != 0 || !server.start(cfg, &err)) {
            fprintf(stderr, "lagoond: %s\n", err.c_str());
            rc = 1;
        } else {
            puddle_on_stop_signal(on_stop);
            std::thread watch([&] {
                puddle_sock s = g_stop.read_end;
                int ready;
                while (puddle_sock_poll(&s, 1, -1, &ready) == 0) {
                }
                server.ask_to_stop();
            });
            puddle_log(PUDDLE_LOG_INFO, "listening on %s port %u, reached at %s", cfg.listen.c_str(), cfg.port, cfg.address.c_str());
            if (lagoon::owner(st).id.empty())
                puddle_log(PUDDLE_LOG_INFO, "no Puddle owns this Lagoon yet: run `lagoond --link` and give the link to yours");
            server.wait();
            puddle_waker_wake(&g_stop);
            watch.join();
            server.stop();
        }
    }
    puddle_store_close(store);
    puddle_storage_close(st);
    return rc;
}
