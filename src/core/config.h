#ifndef PUDDLE_CONFIG_H
#define PUDDLE_CONFIG_H

#include "platform/fsutil.h"
#include "platform/paths.h" /* the default paths, and resolving one: per OS */
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_DATA_DIR_MAX (PUDDLE_PATH_MAX - 128) /* leaves room for the names Puddle creates under it */
#define PUDDLE_MAX_PROFILE_FILES 8

typedef struct {
    char address[64];          /* IPv4 or IPv6 literal; "::" = all interfaces */
    uint16_t port;
    char advertise[128];       /* host:port others should use to reach this Puddle; "" = work it out from address/port */
    char dir[PUDDLE_PATH_MAX]; /* directory of the config file; TLS material lives here */
    char data_dir[PUDDLE_PATH_MAX]; /* chats, keys, pictures (docs/storage.md); profiles are beside the config */
    /* the `profiles:` setting, absolute or config-relative, resolved: where profiles lived before the data folder. Only read
     * once, to bring them into it (core/profile.h). */
    char profile_files[PUDDLE_MAX_PROFILE_FILES][PUDDLE_PATH_MAX];
    size_t nprofile_files;
    /* files: the largest file this Puddle sends or fetches, and the largest it fetches without being asked (docs/files.md).
     * 0 = the default; read them with puddle_files_max_size and puddle_files_auto_download. */
    int64_t files_max_size;
    int64_t files_auto_download; /* -1 = never by itself */
    /* calls: the UDP port every call arrives on (docs/calls.md, "Finding a path"); 0 = the same number as `port`.
     * calls_off: `calls: off`, no calls at all. */
    uint16_t calls_port;
    int calls_off;
    /* log: the lowest puddle_log_level written (base/log.h); PUDDLE_LOG, if set, wins (puddle_config_log_level) */
    int log_level;
    /* unlock_secret_file: a file holding the container secret that unlocks this Puddle's history (core/keyring.h), resolved;
     * "" for none. PUDDLE_UNLOCK_SECRET_FILE, if set, wins (puddle_config_secret_file). */
    char unlock_secret_file[PUDDLE_PATH_MAX];
    /* history: how many days of chats this device copies from the owner's other devices (core/devsync.h); 0 = all of them */
    int history_days;
    /* direct: can others connect to this device itself? 1 yes, -1 no (it needs a Levee), 0 = what the platform usually allows
     * (puddle_needs_levee) */
    int direct;
    char file[PUDDLE_PATH_MAX]; /* the config file itself */
} puddle_config;

/* Can this device be a Puddle by itself, or does it need a Levee to be reached? 1: it needs one. A phone does (nothing can
 * connect in to it, and it sleeps); a computer doesn't. `direct:` in the config overrides, for a phone that can. */
int puddle_needs_levee(const puddle_config *c);

/* Set `advertise:` in the config file (replacing what it said), and in `c`. 0, or -1 with `err`. */
int puddle_config_set_advertise(puddle_config *c, const char *address, char *err, size_t errlen);
/* Write `history:` to the config file: how many days this device keeps of what the owner's others hold; 0 = all. 0 or -1. */
int puddle_config_set_history(puddle_config *c, int days, char *err, size_t errlen);

/* The log level to use: PUDDLE_LOG from the environment if it names one, else `log:`. */
int puddle_config_log_level(const puddle_config *c);

/* The container secret's file: PUDDLE_UNLOCK_SECRET_FILE from the environment if set, else `unlock_secret_file:`; "" for none. */
const char *puddle_config_secret_file(const puddle_config *c);

/* The UDP port calls use. */
static inline uint16_t puddle_calls_port(const puddle_config *c)
{
    return c->calls_port ? c->calls_port : c->port;
}

#define PUDDLE_FILES_DEFAULT_MAX (100LL << 20)
#define PUDDLE_FILES_DEFAULT_AUTO (100LL << 20)

static inline int64_t puddle_files_max_size(const puddle_config *c)
{
    return c && c->files_max_size > 0 ? c->files_max_size : PUDDLE_FILES_DEFAULT_MAX;
}
static inline int64_t puddle_files_auto_download(const puddle_config *c)
{
    int64_t a = !c || c->files_auto_download == 0 ? PUDDLE_FILES_DEFAULT_AUTO : c->files_auto_download < 0 ? 0 : c->files_auto_download;
    int64_t m = puddle_files_max_size(c);
    return a < m ? a : m;
}

/* "100 MiB", "1 GiB", "512 KiB", "250 MB" (1000s), or a plain number of bytes: 0 and the bytes, or -1. */
int puddle_parse_size(const char *s, int64_t *out);

/* Load `path` (NULL = default path). A missing file is created with defaults. Returns 0 on success, -1 with a message in
 * `err` otherwise. */
int puddle_config_load(puddle_config *cfg, const char *path, char *err, size_t errlen);

#ifdef __cplusplus
}
#endif
#endif
