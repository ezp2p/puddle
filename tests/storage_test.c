#include "storage/storage.h"

#include "platform/fsutil.h"

#include <errno.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s [%s]\n", __FILE__, __LINE__, #cond, driver); failures++; } } while (0)

static const char *driver;
static int rm_cb(const char *p, const struct stat *sb, int t, struct FTW *f) { (void)sb; (void)t; (void)f; remove(p); return 0; }

typedef struct { int n; char keys[8][64]; } seen;
static int collect(void *user, const char *key, const char *data, size_t len)
{
    seen *s = user;
    (void)data; (void)len;
    if (s->n < 8) snprintf(s->keys[s->n++], 64, "%s", key);
    return 0;
}
static int stop_at_first(void *user, const char *key, const char *data, size_t len) { (void)key; (void)data; (void)len; ++*(int *)user; return 1; }
static int has(const seen *s, const char *key) { for (int i = 0; i < s->n; i++) if (!strcmp(s->keys[i], key)) return 1; return 0; }

typedef struct { int n; char names[16][64]; int folder[16]; } listed;
static int list_cb(void *user, const char *name, int is_folder)
{
    listed *l = user;
    if (l->n < 16) { snprintf(l->names[l->n], 64, "%s", name); l->folder[l->n++] = is_folder; }
    return 0;
}
static int listed_has(const listed *l, const char *name, int folder)
{
    for (int i = 0; i < l->n; i++) if (!strcmp(l->names[i], name)) return l->folder[i] == folder;
    return 0;
}

/* Blobs, readers and writers: the same for every driver. */
static void blobs(puddle_storage *s)
{
    char *data;
    size_t len;
    CHECK(puddle_blob_get(s, "ponds/p1/pond.json", 0, &data, &len) == 1 && data == NULL);       /* nothing yet */
    CHECK(puddle_blob_exists(s, "ponds") == 0 && puddle_blob_exists(s, "ponds/p1/pond.json") == 0);
    CHECK(puddle_blob_put(s, "ponds/p1/pond.json", "{}", 2) == 0);                               /* folders made as needed */
    CHECK(puddle_blob_exists(s, "ponds") == 2 && puddle_blob_exists(s, "ponds/p1") == 2 && puddle_blob_exists(s, "ponds/p1/pond.json") == 1);
    CHECK(puddle_blob_get(s, "ponds/p1/pond.json", 0, &data, &len) == 0 && len == 2 && !strcmp(data, "{}"));
    free(data);
    CHECK(puddle_blob_get(s, "ponds/p1/pond.json", 1, &data, &len) == -1 && errno == EFBIG);     /* longer than asked for */
    /* appending: made if missing, added to the end */
    CHECK(puddle_blob_append(s, "ponds/p1/1.jsonl", "a\n", 2) == 0 && puddle_blob_append(s, "ponds/p1/1.jsonl", "b\n", 2) == 0);
    CHECK(puddle_blob_get(s, "ponds/p1/1.jsonl", 0, &data, &len) == 0 && len == 4 && !memcmp(data, "a\nb\n", 4));
    free(data);
    /* listing: names once each, folders said */
    listed l = { 0 };
    CHECK(puddle_blob_list(s, "ponds/p1", list_cb, &l) == 0 && l.n == 2 && listed_has(&l, "pond.json", 0) && listed_has(&l, "1.jsonl", 0));
    memset(&l, 0, sizeof l);
    CHECK(puddle_blob_list(s, "", list_cb, &l) == 0 && listed_has(&l, "ponds", 1));
    memset(&l, 0, sizeof l);
    CHECK(puddle_blob_list(s, "nothing/here", list_cb, &l) == 0 && l.n == 0);
    /* reading from any offset */
    puddle_reader *r = puddle_blob_open(s, "ponds/p1/1.jsonl");
    char buf[8];
    CHECK(r && puddle_reader_size(r) == 4);
    CHECK(r && puddle_reader_read(r, 2, buf, sizeof buf) == 2 && !memcmp(buf, "b\n", 2));
    CHECK(r && puddle_reader_read(r, 9, buf, sizeof buf) == 0);                                   /* past the end */
    if (r) puddle_reader_close(r);
    errno = 0;
    CHECK(puddle_blob_open(s, "ponds/p1/none") == NULL && errno == ENOENT);
    CHECK(puddle_blob_open(s, "ponds/p1") == NULL);                                               /* a folder is not a blob */
    /* moving a folder: in one step, never over something */
    CHECK(puddle_blob_put(s, "identity.new-1/keys", "k", 1) == 0 && puddle_blob_put(s, "identity.new-1/chain.jsonl", "c", 1) == 0);
    CHECK(puddle_blob_move(s, "identity.new-1", "identity") == 0);
    CHECK(puddle_blob_exists(s, "identity.new-1") == 0 && puddle_blob_exists(s, "identity/keys") == 1 && puddle_blob_exists(s, "identity/chain.jsonl") == 1);
    CHECK(puddle_blob_put(s, "other/keys", "k", 1) == 0 && puddle_blob_move(s, "other", "identity") == -1 && errno == EEXIST);
    CHECK(puddle_blob_move(s, "ponds/p1/1.jsonl", "ponds/p1/2.jsonl") == 0 && puddle_blob_exists(s, "ponds/p1/2.jsonl") == 1);
    /* removing */
    CHECK(puddle_blob_remove(s, "ponds/p1/2.jsonl") == 0 && puddle_blob_exists(s, "ponds/p1/2.jsonl") == 0);
    CHECK(puddle_blob_remove(s, "ponds/p1/2.jsonl") == 0);                                        /* also when gone */
    CHECK(puddle_blob_remove_all(s, "ponds") == 0 && puddle_blob_exists(s, "ponds") == 0 && puddle_blob_exists(s, "ponds/p1/pond.json") == 0);
    CHECK(puddle_blob_remove_all(s, "ponds") == 0);
    /* writing a piece at a time: nothing there until committed, all of it after */
    CHECK(puddle_blob_put(s, "files/f1", "old", 3) == 0);
    puddle_blob_writer *w = puddle_blob_create(s, "files/f1");
    CHECK(w && puddle_blob_write(w, "ne", 2) == 0 && puddle_blob_write(w, "w!", 2) == 0);
    CHECK(puddle_blob_get(s, "files/f1", 0, &data, &len) == 0 && len == 3 && !memcmp(data, "old", 3));
    free(data);
    CHECK(w && puddle_blob_commit(w) == 0);
    CHECK(puddle_blob_get(s, "files/f1", 0, &data, &len) == 0 && len == 4 && !memcmp(data, "new!", 4));
    free(data);
    w = puddle_blob_create(s, "files/f1");                                                         /* abandoned: nothing changes */
    CHECK(w && puddle_blob_write(w, "x", 1) == 0);
    if (w) puddle_blob_abort(w);
    CHECK(puddle_blob_get(s, "files/f1", 0, &data, &len) == 0 && len == 4);
    free(data);
    memset(&l, 0, sizeof l);
    CHECK(puddle_blob_list(s, "files", list_cb, &l) == 0 && l.n == 1);                              /* no temp file left behind */
    /* records are blobs at their places */
    CHECK(puddle_record_put(s, "people", "bob", "{}", 2) == 0 && puddle_blob_exists(s, "state/people/bob.json") == 1);
    CHECK(puddle_record_put(s, "state", "levee.json", "{}", 2) == 0 && puddle_blob_exists(s, "state/levee.json") == 1);
    /* paths that could reach outside the data folder are refused */
    const char *bad[] = { "", "/etc/passwd", "../x", "a/../b", "a//b", "a/", ".hidden", "a/.b", "a b", "x\\y" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        errno = 0;
        CHECK(puddle_blob_put(s, bad[i], "x", 1) == -1 && errno == EINVAL);
        CHECK(puddle_blob_get(s, bad[i], 0, &data, &len) == -1 && puddle_blob_exists(s, bad[i]) == 0);
        CHECK(puddle_blob_create(s, bad[i]) == NULL && puddle_blob_open(s, bad[i]) == NULL);
    }
}

/* The same checks for every driver: what one keeps, the other keeps the same way. */
static void contract(puddle_storage *s)
{
    char *data;
    size_t len;
    CHECK(puddle_record_get(s, "streams", "alice", &data, &len) == 1 && data == NULL);           /* nothing yet */
    CHECK(puddle_record_put(s, "streams", "alice", "{\"a\":1}", 7) == 0);
    CHECK(puddle_record_get(s, "streams", "alice", &data, &len) == 0 && len == 7 && !strcmp(data, "{\"a\":1}"));
    free(data);
    CHECK(puddle_record_put(s, "streams", "alice", "{\"a\":2}", 7) == 0);                         /* replaced */
    CHECK(puddle_record_get(s, "streams", "alice", &data, &len) == 0 && !strcmp(data, "{\"a\":2}"));
    free(data);
    const char bin[5] = { 'x', 0, 'y', 0, 'z' };                                                 /* bytes, not text */
    CHECK(puddle_record_put(s, "groups", "g1", bin, 5) == 0);
    CHECK(puddle_record_get(s, "groups", "g1", &data, &len) == 0 && len == 5 && !memcmp(data, bin, 5) && data[5] == 0);
    free(data);
    CHECK(puddle_record_put(s, "streams", "bob", "{}", 2) == 0);
    seen all = { 0 };
    CHECK(puddle_record_each(s, "streams", collect, &all) == 0 && all.n == 2 && has(&all, "alice") && has(&all, "bob"));
    int calls = 0;
    CHECK(puddle_record_each(s, "streams", stop_at_first, &calls) == 0 && calls == 1);         /* stops when asked */
    seen none = { 0 };
    CHECK(puddle_record_each(s, "never_used", collect, &none) == 0 && none.n == 0);
    CHECK(puddle_record_remove(s, "streams", "bob") == 0 && puddle_record_get(s, "streams", "bob", &data, &len) == 1);
    CHECK(puddle_record_remove(s, "streams", "bob") == 0);                                      /* again: fine */
    /* single documents */
    CHECK(puddle_record_put(s, "state", "blocks.tsv", "a\t1\n", 4) == 0);
    CHECK(puddle_record_get(s, "state", "blocks.tsv", &data, &len) == 0 && len == 4);
    free(data);
    /* names that could reach outside their place are refused */
    const char *bad[] = { "", "../x", "a/b", ".hidden", "a b", "x\\y" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        errno = 0;
        CHECK(puddle_record_put(s, "streams", bad[i], "x", 1) == -1 && errno == EINVAL);
        CHECK(puddle_record_put(s, bad[i], "k", "x", 1) == -1);
    }
    /* secrets */
    CHECK(puddle_secret_get(s, "owner-token", &data, &len) == 1);
    CHECK(puddle_secret_put(s, "owner-token", "abc", 3) == 0);
    CHECK(puddle_secret_get(s, "owner-token", &data, &len) == 0 && !strcmp(data, "abc"));
    free(data);
}

int main(void)
{
    const char *base = getenv("TMPDIR");
    char root[512], path[700], err[300];
    snprintf(root, sizeof root, "%s/puddle-storage-XXXXXX", base ? base : "/tmp");
    if (!mkdtemp(root)) return 2;

    driver = "memory";
    puddle_storage *m = puddle_storage_open_memory();
    contract(m);
    blobs(m);
    puddle_storage_close(m);

    driver = "files";
    char nothing[700];
    snprintf(nothing, sizeof nothing, "%s/not-yet", root);
    puddle_storage *n = puddle_storage_open_files(nothing, err, sizeof err);                     /* opening makes nothing */
    CHECK(n != NULL && !puddle_path_exists(nothing));
    puddle_storage_close(n);
    puddle_storage *f = puddle_storage_open_files(root, err, sizeof err);
    CHECK(f != NULL);
    contract(f);
    blobs(f);
    snprintf(path, sizeof path, "%s/files/f1", root);                                            /* where blobs go: by their path */
    CHECK(puddle_path_is_file(path));
    snprintf(path, sizeof path, "%s/identity/keys", root);
    CHECK(puddle_path_is_file(path));
    /* where the files driver puts things: the layout docs/storage.md describes */
    snprintf(path, sizeof path, "%s/state/streams/alice.json", root);
    CHECK(puddle_path_is_file(path));
    snprintf(path, sizeof path, "%s/state/groups/g1.json", root);
    CHECK(puddle_path_is_file(path));
    snprintf(path, sizeof path, "%s/state/blocks.tsv", root);
    CHECK(puddle_path_is_file(path));
    snprintf(path, sizeof path, "%s/state/owner-token", root);
    struct stat st;
    CHECK(stat(path, &st) == 0 && (st.st_mode & 077) == 0);                                     /* owner-only */
    /* what is kept survives closing and opening again */
    puddle_storage_close(f);
    f = puddle_storage_open_files(root, err, sizeof err);
    char *data;
    size_t len;
    CHECK(puddle_record_get(f, "streams", "alice", &data, &len) == 0 && !strcmp(data, "{\"a\":2}"));
    free(data);
    /* a stray temp file is not a record */
    snprintf(path, sizeof path, "%s/state/streams/.tmp-1-1", root);
    FILE *t = fopen(path, "w");
    if (t) { fputs("junk", t); fclose(t); }
    seen all = { 0 };
    CHECK(puddle_record_each(f, "streams", collect, &all) == 0 && all.n == 1 && has(&all, "alice"));
    puddle_storage_close(f);

    nftw(root, rm_cb, 16, FTW_DEPTH | FTW_PHYS);
    if (failures) fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
