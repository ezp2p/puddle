#ifndef PUDDLE_FEDERATION_PONDS_H
#define PUDDLE_FEDERATION_PONDS_H

/* Being a member of Ponds (docs/ponds.md; the Pond's routes are in the pond repository's api/pond.yaml). Joining with an invite,
 * what the owner does there (sending, scrolling back, leaving, changing the profile it sees), and following each Pond's events:
 * a thread for each, holding one request open on the Pond so news arrives as it happens, through NAT or a Levee alike. What a
 * Pond says is kept in the context's `ponds` (core/ponds.h). */

#include "core/context.h"
#include "base/json.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Join the Pond a `pond://` link names, showing it the profile `profile_id` (NULL: none). Its id goes to `out_id`, and it is
 * followed from now on. 0, or -1 with `code`: "unreachable" (nobody answered), "not_a_pond" (something answered, but not a
 * Pond), "invite_refused" (the Pond did not accept the invite: unknown, used up, expired or revoked; it does not say which),
 * "no_profile", "failed". */
int puddle_pond_join(puddle_ctx *ctx, const puddle_link *link, const char *profile_id, const char *answers, char out_id[PUDDLE_USER_ID_LEN + 1],
                     const char **code, char **detail);

/* Post `text` to a channel, with `files` (NULL, or the text of a "files" array as the owner's send gives it: files here whole,
 * each sent to the Pond first, docs/ponds.md "Files"). 0, or -1 with `code`: "no_pond", "no_channel", "bad_text", "slow_down",
 * "unreachable", "removed" (the Pond no longer has us), "no_file" (one is not here whole), "files_off" (the Pond takes none),
 * "too_large" (one is over what it takes), "muted" (an operator or administrator muted us), "bad_reply" (`reply_to`, a message
 * in the channel it answers, is not there: protocol 15; 0 for none), "failed". */
int puddle_pond_send(puddle_ctx *ctx, const char *pond, int64_t channel, const char *text, const char *files, size_t files_len,
                     int64_t reply_to, const char **code);

/* Messages older than what is kept, asked of the Pond: its answer (malloc'd, newest first; puddle_ponds_write_page writes it for
 * the owner), kept too if it joins onto what is. 0, or -1 with `code` as for sending. */
int puddle_pond_history(puddle_ctx *ctx, const char *pond, int64_t channel, int64_t before, int limit, char **page, size_t *len,
                        const char **code);

/* The owner wants a file a message carries that is not fetched by itself (larger than files.auto_download, or the message is
 * older than what is kept): fetch it soon, and keep it a week. 0, or -1 with `code`: "no_pond", "no_channel", "too_large". */
int puddle_pond_fetch(puddle_ctx *ctx, const char *pond, int64_t channel, int64_t message, const char *file, const char **code);

/* Files the owner attaches to a page (the Pond's docs/design.md, "Pages"), `files` as a message's: each that is here whole is
 * sent to the Pond (one it already has costs a question); one that is not here is left for the Pond to know. 0, or -1 with
 * `code` as for sending. */
int puddle_pond_upload(puddle_ctx *ctx, const char *pond, const char *files, size_t files_len, const char **code);

/* A file page `page` carries, `size` bytes: fetch it soon, and keep it a week, as puddle_pond_fetch. */
int puddle_pond_page_fetch(puddle_ctx *ctx, const char *pond, int64_t page, const char *file, int64_t size, const char **code);

/* What an operator or administrator asks of the Pond (`target` under /pond/v1/admin/), the answer to a role it offered
 * (/pond/v1/roles/answer), or a picture sent for the icon (/pond/v1/pictures, the bytes as `body`): the Pond's status and
 * answer (malloc'd), as it gave them. 0, or -1 with `code` as for sending. */
int puddle_pond_admin(puddle_ctx *ctx, const char *pond, const char *method, const char *target, const char *body, size_t len,
                      int *status, char **reply, size_t *reply_len, const char **code);

/* A voice channel's request to the Pond (the Pond's docs/voice.md): POST to /pond/v1/channels/{c}/voice/join or under
 * /pond/v1/voice/. The Pond's status and answer (malloc'd), as for puddle_pond_admin; a Pond that no longer has us is
 * -1 "removed". Federation/pondvoice.cpp makes these. */
int puddle_pond_voice_call(puddle_ctx *ctx, const char *pond, const char *target, const char *body, size_t len, int *status, char **reply,
                           size_t *reply_len, const char **code);

/* Leave: tell the Pond (if it can be reached; we leave either way) and forget it, with what was kept of it. 0, or -1 "no_pond". */
int puddle_pond_leave(puddle_ctx *ctx, const char *pond, const char **code);

/* The owner checked a Pond that couldn't prove itself (pond#59): `check_code` is "<the Pond's id>-<its sealing key, base32>", from
 * its operator (`pondctl key code`). 0, or -1 with `code`: "no_pond", "not_needed" (nothing is wrong with it), "bad_code",
 * "other_pond" (the code is for a Pond with another id), "code_refused" (what is there can't answer to it), "unreachable". */
/* Unlocking a locked Pond (pond#60; the wiki's protocol/unlock), for an operator its admin allowed. Setting up makes a key, gives
 * it to the Pond and keeps it: "not_allowed" if the Pond won't have it. Unlocking seals it to what the locked Pond offers, once
 * that is proven: "no_key" if there is none for the key the Pond has now, "not_locked" if it isn't waiting, "unlock_refused". */
int puddle_pond_unlock_setup(puddle_ctx *ctx, const char *pond, const char **code);
int puddle_pond_unlock(puddle_ctx *ctx, const char *pond, const char **code);
int puddle_pond_trust(puddle_ctx *ctx, const char *pond, const char *check_code, const char **code);

/* The profile chosen for "pond:<id>" changed: tell that Pond, soon (its follower carries it). 0, or -1 if we are not in it. */
int puddle_pond_profile_push(puddle_ctx *ctx, const char *pond);
/* Another of the owner's devices is in this Pond (`record`: puddle_ponds_export's): follow it here too. 0, or -1. */
int puddle_pond_adopt(puddle_ctx *ctx, const char *pond, const char *record, size_t len);
/* The owner left it on another device: stop following and forget it here. The Pond has been told already. */
void puddle_pond_drop(puddle_ctx *ctx, const char *pond);

/* Our keys rolled: give every Pond our new chain. */
void puddle_ponds_keys_rolled(puddle_ctx *ctx);

/* The followers: one for each Pond in ctx->ponds, from start until stop. Stopping ends any request that is waiting. */
typedef struct puddle_pond_followers puddle_pond_followers;
puddle_pond_followers *puddle_pond_followers_start(puddle_ctx *ctx);
void puddle_pond_followers_stop(puddle_pond_followers *f);

#ifdef __cplusplus
}

#include <string>

/* A call to a Pond we are in, as the owner's are (sealed to it, believed only with its receipt): its status and answer. false with
 * `code` if no answer came that counts: "no_pond", "unreachable", "not_proven", "removed" (it no longer has us), "failed".
 * Direct messages (federation/pond_dms.cpp) make theirs with this. */
bool puddle_pond_call(puddle_ctx *ctx, const char *pond, const char *method, const std::string &target, const std::string &body,
                      size_t max_body, int total_s, int *status, std::string *reply, const char **code);
#endif
#endif
