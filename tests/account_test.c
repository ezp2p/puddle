/* The account log (core/account.h): records kept as small events, and the same events replayed in any order, from any number
 * of devices, give the same state. */
#include "core/account.h"
#include "core/account_import.h"
#include "storage/migrate.h"
#include "storage/storage.h"

#include <stdio.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

#define J(s) s, strlen(s)

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static int is(puddle_account *a, const char *kind, const char *key, const char *want)
{
    char *got;
    size_t n;
    int rc = puddle_account_get(a, kind, key, &got, &n);
    if (rc != 0)
        return want == NULL && rc == 1;
    int ok = want && strcmp(got, want) == 0;
    if (!ok)
        fprintf(stderr, "  %s/%s is %s\n", kind, key, got);
    free(got);
    return ok;
}

struct names { char n[64][32]; size_t c; };

static int add_name(void *u, const char *name, int f)
{
    struct names *d = (struct names *)u;
    if (!f && d->c < 64)
        snprintf(d->n[d->c++], 32, "%s", name);
    return 0;
}

static int last_name(void *u, const char *name, int f)
{
    (void)f;
    snprintf((char *)u, 32, "%s", name);
    return 0;
}

static int keys_into(void *u, const char *key, const char *j, size_t n)
{
    (void)j;
    (void)n;
    strcat((char *)u, key);
    return 0;
}

/* every event line kept in `st`, in `lines` (up to `max`) */
static size_t lines_of(puddle_storage *st, char **lines, size_t max)
{
    struct names days;
    days.c = 0;
    puddle_blob_list(st, PUDDLE_ACCOUNT_DIR, add_name, &days);
    size_t count = 0;
    for (size_t i = 0; i < days.c; i++) {
        char path[64], *raw;
        size_t n;
        snprintf(path, sizeof path, "%s/%s", PUDDLE_ACCOUNT_DIR, days.n[i]);
        if (puddle_blob_get(st, path, 1 << 24, &raw, &n) != 0)
            continue;
        for (char *save = NULL, *l = strtok_r(raw, "\n", &save); l && count < max; l = strtok_r(NULL, "\n", &save))
            lines[count++] = strdup(l);
        free(raw);
    }
    return count;
}

/* a new storage holding `lines` in the order `order` gives, each in the day file it came from (all one day here) */
static puddle_storage *laid_out(char **lines, const size_t *order, size_t n, const char *day)
{
    puddle_storage *st = puddle_storage_open_memory();
    char path[64];
    snprintf(path, sizeof path, "%s/%s", PUDDLE_ACCOUNT_DIR, day);
    for (size_t i = 0; i < n; i++) {
        CHECK(puddle_blob_append(st, path, lines[order[i]], strlen(lines[order[i]])) == 0);
        CHECK(puddle_blob_append(st, path, J("\n")) == 0);
    }
    return st;
}

static const char *only_day(puddle_storage *st)
{
    static char day[32];
    day[0] = '\0';
    puddle_blob_list(st, PUDDLE_ACCOUNT_DIR, last_name, day);
    return day;
}

static void test_records(void)
{
    puddle_storage *st = puddle_storage_open_memory();
    puddle_account *a = puddle_account_of(st);
    CHECK(a && puddle_account_of(st) == a); /* one per storage */
    CHECK(is(a, "stream", "alice", NULL));

    /* put: only what changed is an event */
    CHECK(puddle_account_put(a, "stream", "alice", J("{\"state\":\"active\",\"note\":\"hi\"}")) == 0);
    CHECK(puddle_account_events(a) == 1);
    CHECK(puddle_account_put(a, "stream", "alice", J("{\"note\":\"hi\",\"state\":\"active\"}")) == 0);
    CHECK(puddle_account_events(a) == 1);
    CHECK(puddle_account_put(a, "stream", "alice", J("{\"state\":\"closed\"}")) == 0); /* one set, one unset */
    CHECK(puddle_account_events(a) == 2);
    CHECK(is(a, "stream", "alice", "{\"state\":\"closed\"}"));
    CHECK(puddle_account_put(a, "stream", "bob", J("{}")) == 0); /* there, with nothing in it */
    CHECK(is(a, "stream", "bob", "{}"));
    CHECK(puddle_account_put(a, "stream", "bob", J("not json")) == -1);

    /* raise: never backwards */
    CHECK(puddle_account_raise(a, "read", "alice", "at", 100) == 0);
    CHECK(puddle_account_raise(a, "read", "alice", "at", 50) == 0);
    CHECK(is(a, "read", "alice", "{\"at\":100}"));

    /* drop, and made again from nothing */
    CHECK(puddle_account_remove(a, "stream", "alice") == 0);
    CHECK(is(a, "stream", "alice", NULL));
    uint64_t before = puddle_account_events(a);
    CHECK(puddle_account_remove(a, "stream", "alice") == 0 && puddle_account_events(a) == before); /* nothing to drop */
    CHECK(puddle_account_put(a, "stream", "alice", J("{\"note\":\"again\"}")) == 0);
    CHECK(is(a, "stream", "alice", "{\"note\":\"again\"}"));

    /* uses: as many as there are */
    CHECK(puddle_account_put(a, "invite", "tok", J("{\"uses\":2}")) == 0);
    CHECK(puddle_account_use(a, "invite", "tok") == 1 && puddle_account_use(a, "invite", "tok") == 1);
    CHECK(puddle_account_use(a, "invite", "tok") == 0 && puddle_account_uses(a, "invite", "tok") == 2);
    CHECK(puddle_account_use(a, "invite", "none") == 0);

    /* sync: the whole kind */
    const char *keys[] = { "x", "y" }, *vals[] = { "{\"t\":1}", "{\"t\":2}" };
    CHECK(puddle_account_sync(a, "block", 2, keys, vals) == 0);
    const char *keys2[] = { "y", "z" }, *vals2[] = { "{\"t\":2}", "{\"t\":3}" };
    CHECK(puddle_account_sync(a, "block", 2, keys2, vals2) == 0);
    CHECK(is(a, "block", "x", NULL) && is(a, "block", "y", "{\"t\":2}") && is(a, "block", "z", "{\"t\":3}"));

    /* each, in order of key */
    char seen[64] = "";
    CHECK(puddle_account_each(a, "block", keys_into, seen) == 0);
    CHECK(strcmp(seen, "yz") == 0);

    /* names it won't take */
    CHECK(puddle_account_put(a, "Stream", "a", J("{}")) == -1 && puddle_account_put(a, "stream", "", J("{}")) == -1);

    /* closed and opened again: replayed to the same */
    char d1[65], d2[65];
    puddle_account_digest(a, d1);
    uint64_t events = puddle_account_events(a);
    char *lines[256];
    size_t n = lines_of(st, lines, 256);
    CHECK(n == events);
    size_t order[256];
    for (size_t i = 0; i < n; i++)
        order[i] = i;
    puddle_storage *again = laid_out(lines, order, n, only_day(st));
    puddle_account *b = puddle_account_of(again);
    puddle_account_digest(b, d2);
    CHECK(strcmp(d1, d2) == 0 && puddle_account_uses(b, "invite", "tok") == 2);

    /* a last line cut off (the battery went mid-append): the rest is whole */
    char path[64];
    snprintf(path, sizeof path, "%s/%s", PUDDLE_ACCOUNT_DIR, only_day(st));
    puddle_storage *cut = laid_out(lines, order, n, only_day(st));
    CHECK(puddle_blob_append(cut, path, lines[0], strlen(lines[0]) / 2) == 0);
    puddle_account_digest(puddle_account_of(cut), d2);
    CHECK(strcmp(d1, d2) == 0);
    puddle_storage_close(cut);

    /* imported twice: one event */
    CHECK(puddle_account_import(b, "person", "carol", J("{\"name\":\"Carol\"}"), 1000) == 0);
    CHECK(puddle_account_import(b, "person", "carol", J("{\"name\":\"Carol\"}"), 1000) == 0);
    puddle_account_digest(b, d1);
    puddle_storage *third = puddle_storage_open_memory();
    char *l2[256];
    size_t n2 = lines_of(again, l2, 256);
    /* the imports are on another day (ts 1000): copy each day as it is */
    for (size_t i = 0; i < n2; i++) {
        const char *ts = strstr(l2[i], "\"ts\":1000,");
        char p[64];
        snprintf(p, sizeof p, "%s/%s", PUDDLE_ACCOUNT_DIR, ts ? "1970-01-01.jsonl" : only_day(st));
        puddle_blob_append(third, p, l2[i], strlen(l2[i]));
        puddle_blob_append(third, p, J("\n"));
    }
    puddle_account_digest(puddle_account_of(third), d2);
    CHECK(strcmp(d1, d2) == 0 && is(puddle_account_of(third), "person", "carol", "{\"name\":\"Carol\"}"));
    puddle_storage_close(third);
    for (size_t i = 0; i < n2; i++)
        free(l2[i]);

    for (size_t i = 0; i < n; i++)
        free(lines[i]);
    puddle_storage_close(again);
    puddle_storage_close(st);
}

/* Two devices change the same records while apart; their events, merged in any order, give one state: the later change
 * of each field, the earlier uses of an invite. */
static void test_two_devices(void)
{
    puddle_storage *one = puddle_storage_open_memory(), *two = puddle_storage_open_memory();
    puddle_account *a = puddle_account_of(one), *b = puddle_account_of(two);
    CHECK(puddle_account_put(a, "invite", "tok", J("{\"uses\":1}")) == 0);
    char *shared[8];
    size_t ns = lines_of(one, shared, 8);
    char path[64];
    snprintf(path, sizeof path, "%s/%s", PUDDLE_ACCOUNT_DIR, only_day(one));
    CHECK(puddle_blob_append(two, path, shared[0], strlen(shared[0])) == 0 && puddle_blob_append(two, path, J("\n")) == 0);
    puddle_storage_close(two); /* b saw it: opened again, with it */
    two = puddle_storage_open_memory();
    CHECK(puddle_blob_append(two, path, shared[0], strlen(shared[0])) == 0 && puddle_blob_append(two, path, J("\n")) == 0);
    b = puddle_account_of(two);
    CHECK(is(b, "invite", "tok", "{\"uses\":1}"));

    /* apart (a little time between, so the order is the one written here) */
    CHECK(puddle_account_put(a, "stream", "dave", J("{\"note\":\"from one\",\"state\":\"active\"}")) == 0);
    CHECK(puddle_account_use(a, "invite", "tok") == 1);
    usleep(3000);
    CHECK(puddle_account_put(b, "stream", "dave", J("{\"note\":\"from two\",\"addr\":\"x\"}")) == 0);
    CHECK(puddle_account_use(b, "invite", "tok") == 1); /* each thinks it had it */
    CHECK(puddle_account_raise(b, "read", "dave", "at", 7) == 0);
    CHECK(puddle_account_raise(a, "read", "dave", "at", 9) == 0);

    char *la[64], *lb[64], *all[128];
    size_t na = lines_of(one, la, 64), nb = lines_of(two, lb, 64), n = 0;
    for (size_t i = 0; i < na; i++)
        all[n++] = la[i];
    for (size_t i = 1; i < nb; i++) /* the shared first event once */
        all[n++] = lb[i];
    char first[65] = "";
    srand(7);
    for (int round = 0; round < 20; round++) {
        size_t order[128];
        for (size_t i = 0; i < n; i++)
            order[i] = i;
        for (size_t i = n; i > 1; i--) {
            size_t j = (size_t)rand() % i, t = order[i - 1];
            order[i - 1] = order[j];
            order[j] = t;
        }
        puddle_storage *m = laid_out(all, order, n, only_day(one));
        puddle_account *c = puddle_account_of(m);
        char d[65];
        puddle_account_digest(c, d);
        if (round == 0) {
            memcpy(first, d, sizeof d);
            CHECK(puddle_account_uses(c, "invite", "tok") == 1); /* the first by (ts, id) */
            CHECK(is(c, "read", "dave", "{\"at\":9}"));
            /* b's put came later: its note wins and its addr is there; b never knew of state, so it stays */
            CHECK(is(c, "stream", "dave", "{\"addr\":\"x\",\"note\":\"from two\",\"state\":\"active\"}"));
        }
        CHECK(strcmp(d, first) == 0);
        puddle_storage_close(m);
    }
    for (size_t i = 0; i < na; i++)
        free(la[i]);
    for (size_t i = 0; i < nb; i++)
        free(lb[i]);
    free(shared[0]);
    (void)ns;
    puddle_storage_close(one);
    puddle_storage_close(two);
}

#define UA "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
#define UB "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbq"

/* What state/ held before (format version 1), brought in whole, each once, and gone from state/ after. */
static void test_import(void)
{
    puddle_storage *st = puddle_storage_open_memory();
    char err[300];
    const char *stream = "{\"v\":1,\"id\":\"" UA "\",\"state\":\"active\"}";
    CHECK(puddle_record_put(st, "streams", UA, J(stream)) == 0);
    CHECK(puddle_record_put(st, "streams", UB, J("{damaged")) == 0);
    CHECK(puddle_record_put(st, "people", UA, J("{\"v\":2,\"name\":\"Ann\"}")) == 0);
    CHECK(puddle_record_put(st, "conversations", UA, J("{\"v\":1,\"chat\":\"c1\",\"kind\":\"dm\",\"read_at\":77,\"unread\":0}")) == 0);
    CHECK(puddle_record_put(st, "conversations", UB, J("{\"v\":1,\"chat\":\"c2\",\"kind\":\"dm\",\"read_at\":0,\"unread\":3}")) == 0);
    CHECK(puddle_record_put(st, "state", "blocks.tsv", J(UB "\t5\nnot an id\t6\n")) == 0);
    CHECK(puddle_record_put(st, "state", "read.tsv", J(UA "\t9\n")) == 0);
    CHECK(puddle_record_put(st, "state", "invites.tsv", J("TOKEN\t1\t2\t3\n")) == 0);
    CHECK(puddle_record_put(st, "state", "access-policy", J("closed\n")) == 0);
    CHECK(puddle_record_put(st, "state", "devices.json",
                            J("{\"v\":1,\"devices\":[{\"name\":\"phone\",\"key\":\"0101010101010101010101010101010101010101010101010101010101010101\","
                              "\"state\":\"active\",\"created\":4}]}")) == 0);
    CHECK(puddle_record_put(st, "state", "profile-places.tsv", J("dm:" UA "\twork\n")) == 0);
    CHECK(puddle_record_put(st, "state", "stream-profiles.tsv", J(UB "\told\n")) == 0); /* superseded by the one above */
    CHECK(puddle_record_put(st, "state", "calls.jsonl", J("{\"id\":\"call1\",\"user\":\"" UA "\"}\n")) == 0);
    CHECK(puddle_record_put(st, "state", "owner-token", J("this device's")) == 0);
    CHECK(puddle_legacy_state(st) == 13);

    CHECK(puddle_account_import_state(st, 1000, NULL, NULL, err, sizeof err) == 0);
    CHECK(puddle_account_import_state(st, 1000, NULL, NULL, err, sizeof err) == 0); /* again: nothing left */
    CHECK(puddle_legacy_state(st) == 0);
    puddle_account *a = puddle_account_of(st);
    CHECK(is(a, "stream", UA, "{\"id\":\"" UA "\",\"state\":\"active\",\"v\":1}"));
    CHECK(is(a, "stream", UB, NULL) && puddle_blob_exists(st, "trash/state--streams--" UB ".json") == 1); /* damaged: kept aside */
    CHECK(is(a, "person", UA, "{\"name\":\"Ann\",\"v\":2}"));
    CHECK(is(a, "read", UA, "{\"at\":77,\"chat\":\"c1\",\"kind\":\"dm\"}") && is(a, "read", UB, NULL));
    CHECK(is(a, "block", UB, "{\"ts\":5}"));
    CHECK(is(a, "stream-read", UA, "{\"at\":9}"));
    CHECK(is(a, "invite", "TOKEN", "{\"created\":1,\"expires\":2,\"uses\":3}"));
    CHECK(is(a, "setting", "access-policy", "{\"value\":\"closed\"}"));
    CHECK(is(a, "place", "dm:" UA, "{\"profile\":\"work\"}") && is(a, "place", "dm:" UB, NULL));
    CHECK(is(a, "call", "call1", "{\"id\":\"call1\",\"user\":\"" UA "\"}"));
    char seen[1024] = "";
    CHECK(puddle_account_each(a, "device", keys_into, seen) == 0 && strlen(seen) == 52);
    char *tok;
    size_t n;
    CHECK(puddle_record_get(st, "state", "owner-token", &tok, &n) == 0); /* this device's: stays */
    free(tok);
    puddle_storage_close(st);
}

int main(void)
{
    test_records();
    test_two_devices();
    test_import();
    if (failures)
        fprintf(stderr, "%d failure(s)\n", failures);
    else
        printf("account: all passed\n");
    return failures ? 1 : 0;
}
