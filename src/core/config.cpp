#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#include <string>
#include "core/link.h"
#include "platform/fsutil.h"
#include "core/config.h"

#include "core/yamltree.h"
#include "base/log.h"
#include "storage/files.h"
#include "platform/fsutil.h"
#include "platform/paths.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define DEFAULT_ADDRESS "127.0.0.1"
#define DEFAULT_PORT 8443

static const char DEFAULT_CONFIG[] =
    "# Puddle configuration\n"
    "\n"
    "# IPv4 or IPv6 address to listen on. \"::\" listens on every interface (IPv4 and IPv6);\n"
    "# \"127.0.0.1\" and \"::1\" are local-only. Put IPv6 addresses in quotes.\n"
    "address: " DEFAULT_ADDRESS "\n"
    "\n"
    "# TCP port for the HTTPS listener.\n"
    "port: 8443\n"
    "\n"
    "# The address other people use to reach you, for your link: \"203.0.113.7:8443\", \"[2001:db8::1]:8443\"\n"
    "# or \"home.example.org:8443\". Needed when address above is \"::\" or 0.0.0.0; otherwise it defaults to\n"
    "# address and port.\n"
    "# advertise: 203.0.113.7:8443\n"
    "\n"
    "# Can others connect to this device itself? Left out, a computer can and a phone can't (it needs a Levee). Set \"yes\"\n"
    "# on a phone that can take connections.\n"
    "# direct: yes\n"
    "\n"
    "# Where chats, keys and pictures are stored. Uncomment to change the platform default.\n"
    "# (Your profiles are files beside this one, in the profiles folder, one each: docs/profiles.md.)\n"
    "# data_dir: /path/to/puddle-data\n"
    "\n"
    "# Everything in the data folder is encrypted. A Puddle with no terminal and no system keychain (a server, Docker) can\n"
    "# unlock with a secret kept in a file apart from the data folder: a Docker or Kubernetes secret, say. Give it to\n"
    "# `puddled --add-secret` once; PUDDLE_UNLOCK_SECRET_FILE, if set, is used instead of this.\n"
    "# unlock_secret_file: /run/secrets/puddle-unlock\n"
    "\n"
    "# With more than one of your own devices (each a whole Puddle), how much of your chats this one copies from the\n"
    "# others: \"full\", or the last so many days. At least one of your devices has to keep full history.\n"
    "# history: 7 days\n"
    "\n"
    "# Files sent in chats (docs/files.md): the largest this Puddle sends or fetches, and the largest it fetches by\n"
    "# itself (bigger ones wait until you ask; \"never\" waits for every one).\n"
    "# files:\n"
    "#   max_size: 100 MiB\n"
    "#   auto_download: 100 MiB\n"
    "\n"
    "# Calls (docs/calls.md) arrive on this UDP port, beside the HTTPS one: forward it too. \"calls: off\" turns them off.\n"
    "# calls:\n"
    "#   port: 8443\n"
    "\n"
    "# How much goes in the log: debug (everything, every request), info (the default), warn, error or critical.\n"
    "# PUDDLE_LOG in the environment, if set, is used instead.\n"
    "# log: info\n";

static void seterr(char *err, size_t n, const char *fmt, ...)
{
    if (!err || !n)
        return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, n, fmt, ap);
    va_end(ap);
}





/* mkdir -p for the parent of `file`. */
static int make_parents(const char *file, char *err, size_t errlen)
{
    char buf[PUDDLE_PATH_MAX];
    snprintf(buf, sizeof buf, "%s", file);
    char *last = strrchr(buf, puddle_path_sep());
    if (!last || last == buf)
        return 0;
    *last = '\0';
    if (puddle_mkdir_p(buf) != 0) {
        seterr(err, errlen, "cannot create %s: %s", buf, strerror(errno));
        return -1;
    }
    return 0;
}

/* a new puddle.yaml with the defaults, unless another process made one first */
static int write_defaults(const char *path, char *err, size_t errlen)
{
    if (make_parents(path, err, errlen) != 0)
        return -1;
    FILE *fp = fopen(path, "wx");
    if (!fp) {
        if (errno == EEXIST)
            return 0; /* lost a race with another process; use theirs */
        seterr(err, errlen, "cannot create %s: %s", path, strerror(errno));
        return -1;
    }
    fputs(DEFAULT_CONFIG, fp);
    fclose(fp);

    return 0;
}

/* "[::1]" and "::" are not valid YAML unquoted; say so rather than leaving a cryptic parser message */
static void add_ipv6_hint(const char *path, char *err, size_t errlen)
{
    FILE *f = fopen(path, "r");
    if (!f)
        return;
    char line[256];
    while (fgets(line, sizeof line, f)) {
        if (strncmp(line, "address:", 8) != 0)
            continue;
        const char *v = line + 8;
        while (*v == ' ' || *v == '\t')
            v++;
        if (*v != '"' && *v != '\'' && (*v == '[' || strchr(v, ':'))) {
            size_t used = strlen(err);
            if (used < errlen)
                snprintf(err + used, errlen - used, " (put IPv6 addresses in quotes, e.g. address: \"::1\")");
        }
        break;
    }
    fclose(f);
}

static int bad(char *err, size_t errlen, const char *path, const ynode *n, const char *what)
{
    seterr(err, errlen, "%s:%d: %s", path, ynode_line(n), what);
    return -1;
}

int puddle_config_load(puddle_config *cfg, const char *path, char *err, size_t errlen)
{
    char defpath[PUDDLE_PATH_MAX];
    if (!path) {
        if (puddle_config_default_path(defpath, sizeof defpath) != 0) {
            seterr(err, errlen, "cannot determine config directory (HOME/APPDATA unset)");
            return -1;
        }
        path = defpath;
    }

    memset(cfg, 0, sizeof *cfg);
    cfg->log_level = PUDDLE_LOG_INFO;
    snprintf(cfg->address, sizeof cfg->address, "%s", DEFAULT_ADDRESS);
    snprintf(cfg->file, sizeof cfg->file, "%s", path);
    cfg->port = DEFAULT_PORT;
    if (puddle_config_default_data_dir(cfg->data_dir, sizeof cfg->data_dir) != 0) {
        seterr(err, errlen, "cannot determine data directory (HOME/LOCALAPPDATA unset)");
        return -1;
    }

    /* directory = everything before the last separator */
    snprintf(cfg->dir, sizeof cfg->dir, "%s", path);
    char *slash = strrchr(cfg->dir, puddle_path_sep());
    if (slash)
        *slash = '\0';
    else
        snprintf(cfg->dir, sizeof cfg->dir, ".");

    if (!puddle_path_exists(path)) {
        if (write_defaults(path, err, errlen) != 0)
            return -1;
    }

    ynode *root = puddle_yaml_parse_file(path, err, errlen);
    if (!root) {
        add_ipv6_hint(path, err, errlen);
        return -1;
    }
    if (ynode_kind(root) != Y_MAP) {
        bad(err, errlen, path, root, "expected settings like \"port: 8443\"");
        goto fail;
    }

    for (size_t i = 0; i < ynode_count(root); i++) {
        const char *key = ynode_key(root, i);
        const ynode *v = ynode_item(root, i);
        const char *s = ynode_scalar(v);
        char what[160];

        if (strcmp(key, "address") == 0) {
            if (ynode_kind(v) == Y_SEQ) {
                bad(err, errlen, path, v, "address is a list; put IPv6 addresses in quotes, e.g. address: \"::1\"");
                goto fail;
            }
            if (!s || !*s || strlen(s) >= sizeof cfg->address) {
                bad(err, errlen, path, v, "address must be an IPv4 or IPv6 address");
                goto fail;
            }
            snprintf(cfg->address, sizeof cfg->address, "%s", s);
        } else if (strcmp(key, "port") == 0) {
            char *end = NULL;
            long p = s ? strtol(s, &end, 10) : 0;
            if (!s || !*s || *end != '\0' || p < 1 || p > 65535) {
                bad(err, errlen, path, v, "port must be a number from 1 to 65535");
                goto fail;
            }
            cfg->port = (uint16_t)p;
        } else if (strcmp(key, "advertise") == 0) {
            if (ynode_is_null(v))
                continue;
            if (!s || !*s || strlen(s) >= sizeof cfg->advertise || strpbrk(s, " \t/@?#")) {
                bad(err, errlen, path, v, "advertise must look like host:port, e.g. \"203.0.113.7:8443\"");
                goto fail;
            }
            snprintf(cfg->advertise, sizeof cfg->advertise, "%s", s);
        } else if (strcmp(key, "data_dir") == 0) {
            if (!s || !*s || puddle_resolve_path(cfg->dir, s, cfg->data_dir, sizeof cfg->data_dir) != 0) {
                bad(err, errlen, path, v, "data_dir must be a folder path");
                goto fail;
            }
            if (strlen(cfg->data_dir) > PUDDLE_DATA_DIR_MAX) {
                bad(err, errlen, path, v, "data_dir path is too long");
                goto fail;
            }
        } else if (strcmp(key, "profiles") == 0) {
            if (ynode_is_null(v))
                continue;
            size_t count = ynode_kind(v) == Y_SEQ ? ynode_count(v) : 1;
            if (count > PUDDLE_MAX_PROFILE_FILES) {
                snprintf(what, sizeof what, "at most %d profile files", PUDDLE_MAX_PROFILE_FILES);
                bad(err, errlen, path, v, what);
                goto fail;
            }
            for (size_t j = 0; j < count; j++) {
                const ynode *item = ynode_kind(v) == Y_SEQ ? ynode_item(v, j) : v;
                const char *f = ynode_scalar(item);
                if (!f || !*f ||
                    puddle_resolve_path(cfg->dir, f, cfg->profile_files[cfg->nprofile_files],
                                        sizeof cfg->profile_files[0]) != 0) {
                    bad(err, errlen, path, item, "profiles must be a file path, or a list of file paths");
                    goto fail;
                }
                cfg->nprofile_files++;
            }
        } else if (strcmp(key, "files") == 0) {
            if (ynode_is_null(v))
                continue;
            if (ynode_kind(v) != Y_MAP) {
                bad(err, errlen, path, v, "files takes max_size and auto_download, e.g. \"max_size: 100 MiB\"");
                goto fail;
            }
            for (size_t j = 0; j < ynode_count(v); j++) {
                const char *fk = ynode_key(v, j);
                const ynode *fv = ynode_item(v, j);
                const char *fs = ynode_scalar(fv);
                int64_t bytes;
                if (strcmp(fk, "auto_download") == 0 && fs && strcmp(fs, "never") == 0) {
                    cfg->files_auto_download = -1;
                } else if ((strcmp(fk, "max_size") == 0 || strcmp(fk, "auto_download") == 0) && fs &&
                           puddle_parse_size(fs, &bytes) == 0 && bytes <= PUDDLE_FILE_HARD_MAX && (bytes > 0 || fk[0] == 'a')) {
                    if (fk[0] == 'm')
                        cfg->files_max_size = bytes;
                    else
                        cfg->files_auto_download = bytes > 0 ? bytes : -1;
                } else if (strcmp(fk, "max_size") == 0 || strcmp(fk, "auto_download") == 0) {
                    snprintf(what, sizeof what, "files.%s must be a size such as \"100 MiB\" or \"1 GiB\" (at most 64 GiB)%s", fk,
                             fk[0] == 'a' ? ", or never" : "");
                    bad(err, errlen, path, fv, what);
                    goto fail;
                } else {
                    snprintf(what, sizeof what, "unknown setting 'files.%.50s'", fk);
                    bad(err, errlen, path, fv, what);
                    goto fail;
                }
            }
        } else if (strcmp(key, "unlock_secret_file") == 0) {
            if (ynode_is_null(v))
                continue;
            if (!s || !*s || puddle_resolve_path(cfg->dir, s, cfg->unlock_secret_file, sizeof cfg->unlock_secret_file) != 0) {
                bad(err, errlen, path, v, "unlock_secret_file must be a file path");
                goto fail;
            }
        } else if (strcmp(key, "direct") == 0) {
            const char *s = ynode_scalar(v);
            if (s && (!strcmp(s, "yes") || !strcmp(s, "true"))) {
                cfg->direct = 1;
            } else if (s && (!strcmp(s, "no") || !strcmp(s, "false"))) {
                cfg->direct = -1;
            } else {
                bad(err, errlen, path, v, "direct must be yes or no");
                goto fail;
            }
        } else if (strcmp(key, "history") == 0) {
            const char *s = ynode_scalar(v);
            char *end = NULL;
            long days = s ? strtol(s, &end, 10) : 0;
            if (s && !strcmp(s, "full")) {
                cfg->history_days = 0;
            } else if (s && end != s && days >= 1 && days <= 36500 && (!strcmp(end, "d") || !strcmp(end, " days"))) {
                cfg->history_days = (int)days;
            } else {
                bad(err, errlen, path, v, "history must be \"full\" or a number of days, e.g. \"7 days\"");
                goto fail;
            }
        } else if (strcmp(key, "log") == 0) {
            if (ynode_is_null(v))
                continue;
            puddle_log_level lv;
            if (!s || puddle_log_level_parse(s, &lv) != 0) {
                bad(err, errlen, path, v, "log must be debug, info, warn, error or critical");
                goto fail;
            }
            cfg->log_level = (int)lv;
        } else if (strcmp(key, "calls") == 0) {
            if (ynode_is_null(v))
                continue;
            if (s && strcmp(s, "off") == 0) {
                cfg->calls_off = 1;
                continue;
            }
            if (ynode_kind(v) != Y_MAP) {
                bad(err, errlen, path, v, "calls takes port, e.g. \"port: 8443\", or is off");
                goto fail;
            }
            for (size_t j = 0; j < ynode_count(v); j++) {
                const char *ck = ynode_key(v, j);
                const ynode *cv = ynode_item(v, j);
                const char *cs = ynode_scalar(cv);
                char *cend = NULL;
                long p = cs ? strtol(cs, &cend, 10) : 0;
                if (strcmp(ck, "port") != 0) {
                    snprintf(what, sizeof what, "unknown setting 'calls.%.50s'", ck);
                    bad(err, errlen, path, cv, what);
                    goto fail;
                }
                if (!cs || !*cs || *cend != '\0' || p < 1 || p > 65535) {
                    bad(err, errlen, path, cv, "calls.port must be a number from 1 to 65535");
                    goto fail;
                }
                cfg->calls_port = (uint16_t)p;
            }
        } else {
            snprintf(what, sizeof what, "unknown setting '%.60s'", key);
            bad(err, errlen, path, v, what);
            goto fail;
        }
    }
    puddle_yaml_free(root);
    return 0;
fail:
    puddle_yaml_free(root);
    return -1;
}

int puddle_parse_size(const char *s, int64_t *out)
{
    if (!s)
        return -1;
    const char *p = s;
    if (*p < '0' || *p > '9')
        return -1;
    long long n = 0;
    for (; *p >= '0' && *p <= '9'; p++) {
        n = n * 10 + (*p - '0');
        if (n > (1LL << 50))
            return -1;
    }
    while (*p == ' ')
        p++;
    static const struct { const char *unit; long long mult; } units[] = {
        { "", 1 }, { "B", 1 }, { "KiB", 1LL << 10 }, { "MiB", 1LL << 20 }, { "GiB", 1LL << 30 },
        { "KB", 1000 }, { "MB", 1000000 }, { "GB", 1000000000 },
    };
    for (const auto &u : units)
        if (strcmp(p, u.unit) == 0) {
            *out = (int64_t)(n * u.mult);
            return 0;
        }
    return -1;
}

const char *puddle_config_secret_file(const puddle_config *c)
{
    const char *env = getenv("PUDDLE_UNLOCK_SECRET_FILE");
    return env && *env ? env : c->unlock_secret_file;
}

int puddle_config_log_level(const puddle_config *c)
{
    puddle_log_level lv;
    const char *env = getenv("PUDDLE_LOG");
    if (env && *env && puddle_log_level_parse(env, &lv) == 0)
        return (int)lv;
    return c->log_level;
}

int puddle_needs_levee(const puddle_config *c)
{
    if (c && c->direct)
        return c->direct < 0;
#if defined(__ANDROID__) || (defined(__APPLE__) && TARGET_OS_IPHONE)
    return 1;
#else
    return 0;
#endif
}

/* `key: value` in the config file, in place of any line that set it before */
static int set_line(const puddle_config *c, const char *key, const std::string &value, char *err, size_t errlen)
{
    FILE *f = fopen(c->file, "rb");
    if (!f) {
        seterr(err, errlen, "cannot read the config file");
        return -1;
    }
    std::string text, line, start = std::string(key) + ":";
    for (int ch; (ch = fgetc(f)) != EOF;) {
        line += (char)ch;
        if (ch == '\n') {
            if (line.compare(0, start.size(), start) != 0)
                text += line;
            line.clear();
        }
    }
    fclose(f);
    if (!line.empty() && line.compare(0, start.size(), start) != 0)
        text += line + "\n";
    text += start + " " + value + "\n";
    if (puddle_write_file_atomic(c->dir, c->file, text.data(), text.size()) != 0) {
        seterr(err, errlen, "cannot write the config file");
        return -1;
    }
    return 0;
}

int puddle_config_set_history(puddle_config *c, int days, char *err, size_t errlen)
{
    if (days < 0 || days > 36500) {
        seterr(err, errlen, "history must be \"full\" or a number of days");
        return -1;
    }
    if (set_line(c, "history", days ? std::to_string(days) + " days" : "full", err, errlen) != 0)
        return -1;
    c->history_days = days;
    return 0;
}

int puddle_config_set_advertise(puddle_config *c, const char *address, char *err, size_t errlen)
{
    puddle_address a;
    if (!address || puddle_address_parse(address, &a) != 0 || strlen(a.address) >= sizeof c->advertise) {
        seterr(err, errlen, "that isn't an address: give an IP address or a host name, with \":port\" if it isn't 443");
        return -1;
    }
    /* a port left out means the one we listen on, which is what people forward */
    char with_port[PUDDLE_ADDR_MAX];
    const char *colon = strrchr(address, ':'), *bracket = strrchr(address, ']');
    int has_port = colon && (bracket ? colon > bracket : strchr(address, ':') == colon);
    if (!has_port)
        snprintf(with_port, sizeof with_port, strchr(a.host, ':') ? "[%s]:%u" : "%s:%u", a.host, c->port);
    else
        snprintf(with_port, sizeof with_port, "%s", a.address);

    if (set_line(c, "advertise", "\"" + std::string(with_port) + "\"", err, errlen) != 0)
        return -1;
    snprintf(c->advertise, sizeof c->advertise, "%s", with_port);
    return 0;
}
