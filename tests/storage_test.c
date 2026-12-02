#include "storage/storage.h"

#include "platform/fsutil.h"

#include <errno.h>
#include <ftw.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/time.h>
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
        if (strcmp(bad[i], "a/b") != 0) /* a collection may be names joined by '/' ("pond_dms/out") */
            CHECK(puddle_record_put(s, bad[i], "k", "x", 1) == -1);
    }
    /* secrets */
    CHECK(puddle_secret_get(s, "owner-token", &data, &len) == 1);
    CHECK(puddle_secret_put(s, "owner-token", "abc", 3) == 0);
    CHECK(puddle_secret_get(s, "owner-token", &data, &len) == 0 && !strcmp(data, "abc"));
    free(data);
}

/* a file at `rel` under `root`, as a killed write leaves it; `old`: last changed an hour ago */
static void leave(const char *root, const char *rel, const char *bytes, size_t n, int old)
{
    char p[800], dir[800];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    snprintf(dir, sizeof dir, "%s", p);
    *strrchr(dir, '/') = '\0';
    puddle_mkdir_p(dir);
    FILE *f = fopen(p, "wb");
    if (f) { fwrite(bytes, 1, n, f); fclose(f); }
    if (old) {
        struct timeval tv[2];
        gettimeofday(&tv[0], NULL);
        tv[0].tv_sec -= 3600;
        tv[1] = tv[0];
        utimes(p, tv);
    }
}

static int file_is(const char *root, const char *rel, const char *want)
{
    char p[800], buf[256];
    snprintf(p, sizeof p, "%s/%s", root, rel);
    FILE *f = fopen(p, "rb");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = '\0';
    return strcmp(buf, want) == 0;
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

    /* the trash can: temporary files a kill left behind are moved to trash/, named for where they were; one the trash has
     * already is deleted; one being written now is left alone; and nothing else is touched */
    driver = "files (trash)";
    f = puddle_storage_open_files(root, err, sizeof err);
    CHECK(puddle_blob_put(f, "files/big", "the whole file", 14) == 0);
    leave(root, "files/.tmp-blob-1-1", "half of it", 10, 1);
    leave(root, "chats/abc/.tmp-blob-2-7", "a day, half", 11, 1);
    leave(root, "media/.tmp-blob-3-3", "still writing", 13, 0); /* changed just now */
    puddle_trash_report r;
    CHECK(puddle_storage_trash_leftovers(f, 60 * 1000, &r) == 0);
    CHECK(r.moved == 2 && r.moved_bytes == 21 && r.duplicates == 0 && r.files == 2 && r.bytes == 21);
    CHECK(file_is(root, "trash/files--tmp-blob-1-1", "half of it"));
    CHECK(file_is(root, "trash/chats--abc--tmp-blob-2-7", "a day, half"));
    CHECK(file_is(root, "media/.tmp-blob-3-3", "still writing"));
    char *got;
    size_t glen;
    CHECK(puddle_blob_get(f, "files/big", 100, &got, &glen) == 0 && glen == 14);
    free(got);
    /* again: the same name in the trash already, other bytes: a second name; the same bytes as one in it: deleted */
    leave(root, "files/.tmp-blob-1-1", "other half", 10, 1);
    leave(root, "files/.tmp-9-9", "half of it", 10, 1);
    CHECK(puddle_storage_trash_leftovers(f, 60 * 1000, &r) == 0 && r.moved == 1 && r.duplicates == 1 && r.files == 3 && r.bytes == 31);
    snprintf(path, sizeof path, "%s/files/.tmp-9-9", root);
    CHECK(!puddle_path_exists(path));
    CHECK(file_is(root, "trash/files--tmp-blob-1-1-2", "other half"));
    puddle_storage_close(f);
    puddle_storage *mem = puddle_storage_open_memory();                                         /* memory: nothing to do */
    CHECK(puddle_storage_trash_leftovers(mem, 0, &r) == 0 && r.moved == 0 && r.files == 0);
    puddle_storage_close(mem);

    /* with the history key, a record is named by a tag, so its key doesn't show; one kept by its key from before is still read,
     * listed once, and moved to its tag by puddle_record_move_legacy */
    driver = "files (tags)";
    unsigned char hk[32];
    for (int i = 0; i < 32; i++) hk[i] = (unsigned char)(i * 7 + 1);
    f = puddle_storage_open_files(root, err, sizeof err);
    CHECK(puddle_record_put(f, "groups", "old-group", "{\"was\":1}", 9) == 0);                 /* before the key */
    puddle_storage_set_history_key(f, hk);
    CHECK(puddle_record_put(f, "groups", "new-group", "{\"n\":2}", 7) == 0);
    CHECK(puddle_record_put(f, "pond_dms/out", "letter1", "{}", 2) == 0);                       /* a collection in a folder */
    snprintf(path, sizeof path, "%s/state/groups/new-group.json", root);
    CHECK(!puddle_path_exists(path));
    char tag[PUDDLE_TAG_LEN + 1];
    CHECK(puddle_storage_tag(f, "record", "groups/new-group", tag) == 0);
    snprintf(path, sizeof path, "%s/state/groups/%s", root, tag);
    CHECK(puddle_path_is_file(path));
    CHECK(puddle_record_get(f, "groups", "new-group", &data, &len) == 0 && len == 7 && !strcmp(data, "{\"n\":2}"));
    free(data);
    CHECK(puddle_record_get(f, "groups", "old-group", &data, &len) == 0 && len == 9);
    free(data);
    CHECK(puddle_record_get(f, "pond_dms/out", "letter1", &data, &len) == 0 && len == 2);
    free(data);
    CHECK(puddle_record_legacy_count(f) >= 2); /* old-group, and the earlier tests' streams/alice and groups/g1 */
    seen g = { 0 };
    CHECK(puddle_record_each(f, "groups", collect, &g) == 0 && has(&g, "new-group") && has(&g, "old-group"));
    int before = g.n;
    CHECK(puddle_record_move_legacy(f, NULL, NULL) == 0 && puddle_record_legacy_count(f) == 0);
    snprintf(path, sizeof path, "%s/state/groups/old-group.json", root);
    CHECK(!puddle_path_exists(path));
    seen g2 = { 0 };
    CHECK(puddle_record_each(f, "groups", collect, &g2) == 0 && g2.n == before && has(&g2, "old-group"));
    CHECK(puddle_record_get(f, "groups", "old-group", &data, &len) == 0 && !strcmp(data, "{\"was\":1}"));
    free(data);
    CHECK(puddle_record_remove(f, "groups", "old-group") == 0 && puddle_record_get(f, "groups", "old-group", &data, &len) == 1);
    /* a tagged record whose key doesn't match its name (swapped by someone with the folder) isn't read as that key */
    char other[PUDDLE_TAG_LEN + 1], from[800], to[800];
    CHECK(puddle_storage_tag(f, "record", "groups/g1", other) == 0);
    snprintf(from, sizeof from, "%s/state/groups/%s", root, tag);
    snprintf(to, sizeof to, "%s/state/groups/%s", root, other);
    CHECK(rename(from, to) == 0);
    CHECK(puddle_record_get(f, "groups", "g1", &data, &len) == -1);
    puddle_storage_close(f);

    nftw(root, rm_cb, 16, FTW_DEPTH | FTW_PHYS);
    if (failures) fprintf(stderr, "%d failure(s)\n", failures);
    return failures ? 1 : 0;
}
