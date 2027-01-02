/* leveectl: setting up a Levee from its own machine (README.md, "Setting up").
 *
 *   leveectl [-c levee.yaml] init              make the key and certificate; says the Levee's id
 *   leveectl [-c levee.yaml] join [--replace]  a join link for the Puddle; --replace when another is joined now
 *   leveectl [-c levee.yaml] snapshot          take a snapshot now (`snapshots` in levee.yaml)
 *   leveectl [-c levee.yaml] link              the link a Puddle binds this Levee with (for backups after a loss, too)
 *   leveectl [-c levee.yaml] release           forget which Puddle owns its seeding, voice and storage
 *   leveectl [-c levee.yaml] status            who is joined, what waits
 *   leveectl [-c levee.yaml] key               whether levee.key is wrapped
 *   leveectl [-c levee.yaml] key wrap [--secret-file F] [--passphrase]   keep levee.key wrapped (store.h)
 *   leveectl [-c levee.yaml] key unwrap        keep it as a plain hex line again */

#include "bind.h"
#include "qr.h"
#include "config.h"
#include "store.h"
#include "tls.h"
#include "util.h"
#include "snapshot.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <termios.h>
#include <unistd.h>
#include <vector>

using namespace levee;

static const char USAGE[] = "usage: leveectl [-c levee.yaml] init | join [--replace] | link | release | status | snapshot |\n"
                            "       key [wrap [--secret-file F] [--passphrase] | unwrap]\n";

/* what the terminal types, not shown */
static std::string read_hidden(const char *prompt)
{
    fputs(prompt, stderr);
    struct termios was, quiet;
    bool tty = tcgetattr(0, &was) == 0;
    if (tty) {
        quiet = was;
        quiet.c_lflag &= ~(tcflag_t)ECHO;
        tcsetattr(0, TCSAFLUSH, &quiet);
    }
    std::string out;
    int ch;
    while ((ch = getchar()) != EOF && ch != '\n')
        out += (char)ch;
    if (tty)
        tcsetattr(0, TCSAFLUSH, &was);
    fputs("\n", stderr);
    return out;
}

/* leveectl key ...: how levee.key is kept (store.h) */
static int key_command(const Config &cfg, const Unlock &unlock, const std::vector<std::string> &args)
{
    std::string err, id;
    if (args.empty()) {
        bool wrapped = key_wrapped(cfg.data_dir, &id);
        Key k;
        if (!wrapped && !load_or_create_key(cfg.data_dir, k, err)) {
            fprintf(stderr, "leveectl: %s\n", err.c_str());
            return 1;
        }
        printf("id        %s\nlevee.key %s\n", wrapped ? id.c_str() : k.id.c_str(),
               wrapped ? "wrapped: leveed needs its secret or passphrase to start" : "plain: anyone with a copy of the data folder has it");
        return 0;
    }
    Unlock ways;
    if (args[0] == "wrap") {
        bool pass = false;
        for (size_t i = 1; i < args.size(); i++) {
            if (args[i] == "--secret-file" && i + 1 < args.size()) {
                if (!read_file(args[++i], ways.secret)) {
                    fprintf(stderr, "leveectl: could not read %s\n", args[i].c_str());
                    return 1;
                }
                while (!ways.secret.empty() && (ways.secret.back() == '\n' || ways.secret.back() == '\r'))
                    ways.secret.pop_back();
            } else if (args[i] == "--passphrase") {
                pass = true;
            } else {
                fputs(USAGE, stderr);
                return 2;
            }
        }
        if (pass) {
            ways.passphrase = read_hidden("new passphrase: ");
            if (ways.passphrase.empty() || ways.passphrase != read_hidden("again: ")) {
                fprintf(stderr, "leveectl: the two passphrases differ, or are empty\n");
                return 1;
            }
        }
        if (ways.secret.empty() && ways.passphrase.empty()) {
            fprintf(stderr, "leveectl: say how to unlock it: --secret-file <file>, --passphrase, or both\n");
            return 1;
        }
    } else if (args[0] != "unwrap" || args.size() != 1) {
        fputs(USAGE, stderr);
        return 2;
    }
    if (!rewrap_key(cfg.data_dir, unlock, ways, err)) {
        fprintf(stderr, "leveectl: %s\n", err.c_str());
        return 1;
    }
    printf("%s\n", ways.secret.empty() && ways.passphrase.empty() ? "levee.key is plain again"
                                                                  : "levee.key is wrapped: give leveed its secret or passphrase to start it");
    return 0;
}

int main(int argc, char **argv)
{
    std::string path = "levee.yaml", cmd;
    bool replace = false;
    std::vector<std::string> rest;
    for (int i = 1; i < argc; i++) {
        if ((!strcmp(argv[i], "-c") || !strcmp(argv[i], "--config")) && i + 1 < argc)
            path = argv[++i];
        else if (cmd == "key")
            rest.push_back(argv[i]);
        else if (!strcmp(argv[i], "--replace"))
            replace = true;
        else if (cmd.empty())
            cmd = argv[i];
        else
            cmd = "?";
    }
    if (cmd != "init" && cmd != "join" && cmd != "link" && cmd != "release" && cmd != "status" && cmd != "key" && cmd != "snapshot") {
        fputs(USAGE, stderr);
        return 2;
    }
    Config cfg;
    Key key;
    Store store;
    std::string err;
    Unlock unlock; /* levee.key wrapped (store.h): unlocked as leveed unlocks it */
    if (!load_config(path, cfg, err) || !unlock_from_env(cfg.unlock_secret_file, key_wrapped(cfg.data_dir) && isatty(0), unlock, err)) {
        fprintf(stderr, "leveectl: %s\n", err.c_str());
        return 1;
    }
    if (cmd == "key")
        return key_command(cfg, unlock, rest);
    if (cmd == "snapshot") { /* one now, to where `snapshots` says */
        if (!cfg.snapshots.on()) {
            fprintf(stderr, "leveectl: no `snapshots` in levee.yaml\n");
            return 1;
        }
        if (!take_snapshot(cfg, wall_ms(), err)) {
            fprintf(stderr, "leveectl: %s\n", err.c_str());
            return 1;
        }
        return 0;
    }
    if (!load_or_create_key(cfg.data_dir, key, err, unlock) || !ensure_certificate(cfg.data_dir, err) ||
        !store.open(cfg.data_dir, err)) {
        fprintf(stderr, "leveectl: %s\n", err.c_str());
        return 1;
    }
    Join &j = store.join();
    std::unique_ptr<node::Home> home;
    if (cfg.roles.node()) {
        home = std::make_unique<node::Home>();
        if (!home->open(cfg.data_dir, err)) {
            fprintf(stderr, "leveectl: %s\n", err.c_str());
            return 1;
        }
    }
    if (cmd == "release") {
        if (!home || !node::release(home->st)) {
            fprintf(stderr, "leveectl: %s\n", home ? "could not release it" : "this Levee only relays; there is nothing to release");
            return 1;
        }
        return 0;
    }
    if (cmd == "link") {
        /* with a join token while no Puddle relays through it */
        std::string join;
        if (cfg.roles.relay && j.puddle.empty()) {
            if (!open_join_token(j, cfg.join_token, cfg.join_expiry_hours, wall_ms(), false, err) || !store.save_join()) {
                fprintf(stderr, "leveectl: could not make the join link %s\n", err.c_str());
                return 1;
            }
            join = join_link(cfg.data_dir, cfg.address, key, j.token);
        }
        const std::string link = bind_link(cfg, join, home.get());
        if (link.empty()) {
            fprintf(stderr, "leveectl: a Puddle is joined; `join --replace` makes a link another may join with\n");
            return 1;
        }
        printf("%s\n", link.c_str());
        fflush(stdout);
        if (isatty(1))
            print_qr(stdout, link);
        return 0;
    }
    if (cmd == "init") {
        printf("Levee %s, reached at %s\n", key.id.c_str(), address_with_port(cfg.address).c_str());
        return 0;
    }
    if (cmd == "status") {
        printf("Levee %s, reached at %s\n", key.id.c_str(), address_with_port(cfg.address).c_str());
        printf("Puddle: %s\n", j.puddle.empty() ? "none joined" : j.puddle.c_str());
        printf("friends and phones it knows: %zu\n", store.peers().size());
        printf("waiting for the Puddle: %zu (%.0f KB)\n", store.spooled_after(0, SIZE_MAX, SIZE_MAX).size(), (double)store.spool_bytes() / 1024);
        size_t ready = 0; /* a file still being left here isn't waiting for anyone yet */
        for (const FileMeta &f : store.files())
            ready += f.ready;
        printf("files waiting for friends: %zu (%.1f MB)\n", ready, (double)store.files_bytes() / (1 << 20));
        printf("join link open: %s\n", j.token.empty() ? "no" : "yes");
        printf("offers:%s%s%s%s\n", cfg.roles.relay ? " relay" : "", cfg.roles.seed ? " seed" : "",
               cfg.roles.voice ? " voice" : "", cfg.roles.store ? " store" : "");
        if (home) {
            const std::string by = node::owner(home->st).id;
            printf("node:  %s\nowner: %s\n", home->key.id.c_str(), by.empty() ? "none (`link` to bind it)" : by.c_str());
        }
        return 0;
    }
    /* join */
    if (!cfg.roles.relay) {
        fprintf(stderr, "leveectl: this Levee doesn't relay (`roles` in levee.yaml); `link` gives what it offers\n");
        return 1;
    }
    if (!open_join_token(j, cfg.join_token, cfg.join_expiry_hours, wall_ms(), replace, err)) {
        fprintf(stderr, "leveectl: %s\n", err.c_str());
        return 1;
    }
    if (!store.save_join()) {
        fprintf(stderr, "leveectl: could not save the join link\n");
        return 1;
    }
    const std::string link = bind_link(cfg, join_link(cfg.data_dir, cfg.address, key, j.token), home.get());
    printf("%s\n", link.c_str());
    fflush(stdout);
    if (isatty(1)) print_qr(stdout, link); /* a script reading the link gets only the link */
    if (j.expires)
        fprintf(stderr, "It expires in %g hours.\n", cfg.join_expiry_hours);
    fprintf(stderr, "Give this to the Puddle (Settings, Levee). It is good once.\n");
    return 0;
}
