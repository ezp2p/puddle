#ifndef PUDDLE_MEDIA_H
#define PUDDLE_MEDIA_H

/* Images kept by what they are: the blob media/<sha256> (storage/storage.h), or once there is the history key media/<the tag
 * of the sha256> (kind "file", as storage/files.h), so a known picture's hash doesn't show it is here. Our own profile images are put there when profiles load; a
 * friend's are fetched into it. A file is named by its hash, so it is only ever the one thing, and what is stored is
 * checked to be it. */

#include <stddef.h>
#include <stdint.h>

#include "storage/storage.h"

#ifdef __cplusplus
extern "C" {
#endif

/* PLACEHOLDER limit so a mistaken path can't copy something huge into the data directory.
 * The real policy is an open question (docs/discuss-later.md). */
#define PUDDLE_IMAGE_MAX_BYTES (25u * 1024 * 1024)

/* The kind of image these bytes are (image/png, image/jpeg, image/gif or image/webp), judged by what the file starts with, never
 * by what it is called or claims; NULL for anything else. */
const char *puddle_image_sniff(const unsigned char *bytes, size_t len);

/* Is `hash` a SHA-256 in the one spelling we keep (64 lower-case hex characters)? */
int puddle_media_hash_valid(const char *hash);

/* Images still named by their hashes (from before format version 3, or written without the key): how many, and each moved
 * to its tag's name with `step(ctx)` after each (nonzero stops: 1). 0, 1 stopped, -1 (also without the key). */
int puddle_media_legacy_count(puddle_storage *storage);
int puddle_media_move_legacy(puddle_storage *storage, int (*step)(void *ctx), void *ctx);

/* 1 if we hold that image. */
int puddle_media_have(puddle_storage *storage, const char *hash);

/* Read an image: malloc'd bytes in *data, its type in `mime` (judged from its bytes). 0, 1 if we do not hold it, -1 on error.
 * Never more than `max` bytes. */
int puddle_media_read(puddle_storage *storage, const char *hash, size_t max, unsigned char **data, size_t *len, char mime[40]);

/* Keep an image fetched from a friend, after checking it: its SHA-256 is `hash`, its length is `expected_size`, and its bytes
 * are an image of the type `expected_mime` said. 0 stored (or already held), -1 with a reason in `err`. */
int puddle_media_store(puddle_storage *storage, const char *hash, const unsigned char *data, size_t len, uint64_t expected_size,
                       const char *expected_mime, char *err, size_t errlen);

#ifdef __cplusplus
}
#endif
#endif
