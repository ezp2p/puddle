#include "core/ponds.h"
#include "core/devsync.h"

#include "base/encoding.h"
#include "base/hash.h"
#include "base/log.h"
#include "base/text.h"
#include "core/profile.h"
#include "platform/clock.h"
#include "platform/fsutil.h"

#include <puddle_proto.h>

#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <cctype>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>

#define NAME_MAX_CHARS 100
#define DESCRIPTION_MAX_CHARS 1000
#define TOPIC_MAX_CHARS 1024
#define CHANNEL_NAME_MAX 32
#define MAX_CHANNELS 500
#define MAX_FEATURES 64
#define MAX_ROLES 200      /* roles for channels in one Pond (the Pond keeps to 200) */
#define ROLE_NAME_MAX 32   /* characters */
#define FEATURE_MAX 32
#define FILE_MAX (64u << 20)

namespace {

struct Msg {
    int64_t id = 0, ts = 0;
    int64_t edited = 0; /* when it was last edited, as the Pond says (protocol 14); 0 never */
    std::string author, text;
    std::string files; /* the cleaned "files" array, or "" for none */
    /* protocol 15 (the Pond's docs/design.md, "Replies, reactions and mentions"), each cleaned JSON or "" for none: what it
     * replies to ({id, author, text, files?} or {id, deleted: true}), its reactions ([{emoji, count, members}]), and whom it
     * mentions ({members?, roles?, everyone?}) */
    int64_t reply_to = 0;
    std::string reply, reactions, mentions;
};

/* What a channel allows and denies one role, or everyone (role 0): permission names (the Pond's docs/design.md, "Permissions") */
struct ChannelOverride {
    int64_t role = 0;
    std::vector<std::string> allow, deny;
};

constexpr int64_t TYPING_MS = 6000; /* how long "is typing" lasts without being said again */

struct Channel {
    int64_t id = 0, position = 0;
    std::string name, topic;
    bool voice = false;     /* a voice channel (the Pond's docs/voice.md); text otherwise, and before protocol 4 */
    std::string voice_server; /* a voice channel's choice of voice server, "" any (feature `voice_servers`) */
    bool restricted = false;    /* not open to everyone: operators, administrators and those with one of `roles` (protocol 9) */
    std::vector<int64_t> roles; /* the roles for channels that may see it */
    std::vector<ChannelOverride> overrides; /* what it allows and denies each role, 0 everyone (protocol 13) */
    std::deque<Msg> recent; /* oldest first */
    bool filled = false;    /* the newest messages are held (so new ones can simply be added) */
    bool complete = false;  /* everything back to the channel's first message is held */
};

struct Member {
    std::string profile; /* cleaned JSON, or "" for none */
    int64_t joined = 0;
    std::string role = "member"; /* operator, administrator or member (the Pond's docs/design.md, "Roles") */
    int64_t muted = -1;          /* muted by an operator or administrator: -1 not, 0 until unmuted, else until then (ms; protocol 7) */
    bool dms = true;             /* takes direct messages here (protocol 8; docs/pond-dms.md) */
    std::vector<int64_t> roles;  /* the roles for channels they hold (protocol 9; the Pond's docs/design.md, "Roles for channels") */
    bool role_color = false;     /* their name in their highest coloured role's colour, as they chose (protocol 12) */
};

/* A role: named by the Pond's operators and administrators, given to members, asked for by channels; and, from protocol 10,
 * what it lets its members do, its colour, and whether the member list shows it apart (the Pond's docs/design.md,
 * "Permissions"). A Pond keeps its roles in order, highest first, and so does `Pond::roles`. */
struct PondRole {
    int64_t id = 0;
    std::string name;
    std::string color;                    /* "#rrggbb", or "" for none */
    bool hoist = false;
    std::vector<std::string> permissions; /* names, as the Pond says them */
};

/* A page the Pond shows above its channels (the Pond's docs/design.md, "Pages"): what /info lists of it. Its body is asked for
 * when it is opened. */
struct PondPage {
    int64_t id = 0;
    std::string title, kind;
    int64_t updated = 0;
    bool restricted = false;    /* for some roles only (protocol 13) */
    std::vector<int64_t> roles;
};
#define MAX_PAGES 50
#define PAGE_TITLE_MAX 64

/* Someone in one of the Pond's voice channels now (the Pond's docs/voice.md, "Who is in it"): only in memory, as the Pond says
 * it in /info and its `voice` and `voice_left` events. */
struct InVoice {
    int64_t channel = 0, slot = 0;
    std::string member;
    bool muted = false, deafened = false, camera = false, screen = false;
    bool server_muted = false, speak = true, video = true; /* by a moderator; what the channel lets them do (protocol 13) */
};

/* One of the Pond's voice servers, as /info lists them ("pond" is the Pond itself) */
struct VoiceServer {
    std::string id, address, location;
};
#define MAX_VOICE_SERVERS 1024

struct Pond {
    std::vector<VoiceServer> voice_servers;
    std::string id, address, name, description, status = "connecting";
    int64_t cursor = 0, joined = 0;
    int64_t protocol = 1;              /* what /info says it speaks (the Pond's docs/design.md, "Versions") */
    int64_t files_max = -1;            /* the largest file it takes; 0 turned off, -1 it does not say (a Pond without files) */
    int64_t offer = 0;                 /* a role it offers us, waiting for the owner's answer; 0 for none */
    std::string offer_role;
    std::string icon;                  /* its icon as {hash, mime, size}, cleaned; "" for none (protocol 6, feature `pictures`) */
    std::string banner;                /* the picture over its name in the channel list, the same; "" for none (protocol 11) */
    int dms = -1;                      /* direct messages between members: 1 on, 0 off, -1 it does not say (protocol 8) */
    bool role_colors_enforced = false; /* every member's name in their role's colour, whatever they chose (protocol 12) */
    int64_t dm_files_max = 0;          /* the largest file one may carry; 0 none */
    std::vector<std::string> features;
    int64_t addr_seq = 0;                /* of the newest list of addresses it has told us */
    std::vector<std::string> addresses;  /* where it is reached, the one to use first; `address` is the one in use */
    std::string key;      /* the Pond's public key, hex, as its /info says; its id is base32(SHA-256(key)) */
    std::string keys;     /* its key chain as it last told it (pond#58); "" if it has none. Only ever added to. */
    std::string unlock, unlock_kid; /* the key that unlocks it, hex, and for which of its keys (pond#60); "" if we have none */
    std::string seal_key; /* its sealing key, hex (spec/09): what every request to it is sealed to */
    std::string me;
    std::vector<Channel> channels;
    std::map<int64_t, std::map<std::string, int64_t>> typing; /* who is writing where (protocol 15): until when, never kept */
    std::map<std::string, Member> members;
    std::vector<InVoice> voice;
    std::vector<PondRole> roles; /* protocol 9 */
    std::vector<PondPage> pages; /* protocol 11, in the Pond's order */
    std::vector<std::string> everyone; /* what everyone may do (protocol 13); empty with `everyone_said` false: it doesn't say */
    bool everyone_said = false;
    int shop_payments = -1;      /* the shop takes payments: 1, 0, -1 it doesn't say (protocol 13) */
    bool shop_test = true;
    std::map<int64_t, int64_t> mentioned; /* channel: messages that mention us, not yet seen by the owner (protocol 15) */
    int64_t voice_kicks = 0;     /* times a moderator disconnected us from voice, since this Puddle started */
    std::string voice_kicked_by;
};

} // namespace

struct puddle_ponds {
    std::string dir = "ponds"; /* in the data folder (storage/storage.h) */
    puddle_storage *storage;
    puddle_storage *owned = NULL; /* the files driver opened for a data directory; NULL when handed one */
    puddle_pond_profile_clean clean;
    std::mutex mu;
    std::map<std::string, Pond> ponds;
    uint64_t version = 1;
};

/* ---------------------------------------------------------------- reading what a Pond sends */

static bool member(puddle_span obj, const char *key, puddle_span *out)
{
    return puddle_json_member(obj.p, obj.len, key, out) == 0;
}

static bool get_int(puddle_span obj, const char *key, int64_t *out)
{
    puddle_span v;
    return member(obj, key, &v) && puddle_json_int64(v, out) == 0;
}

/* A string member, cleaned (valid UTF-8, no control characters, newlines only if `multiline`) and cut to `max` characters. */
static bool get_text(puddle_span obj, const char *key, size_t max, int multiline, std::string &out)
{
    puddle_span v;
    if (!member(obj, key, &v) || v.len > max * 8 + 64)
        return false;
    std::string raw(v.len + 1, '\0'), clean(v.len * 3 + 8, '\0');
    size_t chars;
    if (puddle_json_string(v, raw.data(), raw.size()) != 0 ||
        puddle_clean_text(raw.c_str(), strlen(raw.c_str()), (size_t)-1 / 4, multiline, clean.data(), clean.size(), &chars) != 0)
        return false;
    puddle_text_cut(clean.data(), max);
    out = clean.c_str();
    return true;
}

static bool channel_name_ok(const std::string &s)
{
    if (s.empty() || s.size() > CHANNEL_NAME_MAX)
        return false;
    for (char c : s)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-'))
            return false;
    return true;
}

/* `key`: an array of ids above 0, into `out`; anything else (absent, null, not ids) is none. false if it was not an array. */
static bool get_ids(puddle_span obj, const char *key, std::vector<int64_t> &out)
{
    puddle_span arr, item;
    out.clear();
    if (!member(obj, key, &arr) || !arr.len || *arr.p != '[')
        return false;
    size_t cur = 0;
    int64_t n;
    while (puddle_json_array_next(arr, &cur, &item) == 1 && out.size() < MAX_ROLES)
        if (puddle_json_int64(item, &n) == 0 && n > 0)
            out.push_back(n);
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return true;
}

static void write_ids(puddle_jw *w, const char *key, const std::vector<int64_t> &ids)
{
    puddle_jw_key(w, key);
    puddle_jw_array(w);
    for (int64_t id : ids)
        puddle_jw_int(w, id);
    puddle_jw_end_array(w);
}

/* `key`: permission names ([a-z_], up to 32 each, up to 32 of them), into `out`; false if it is not an array */
static bool get_names(puddle_span obj, const char *key, std::vector<std::string> &out)
{
    puddle_span arr, item;
    out.clear();
    if (!member(obj, key, &arr) || !arr.len || *arr.p != '[')
        return false;
    size_t cur = 0;
    while (puddle_json_array_next(arr, &cur, &item) == 1 && out.size() < 32) {
        char name[33];
        if (puddle_json_string(item, name, sizeof name) == 0 && name[0] &&
            std::all_of(name, name + strlen(name), [](char c) { return (c >= 'a' && c <= 'z') || c == '_'; }))
            out.push_back(name);
    }
    return true;
}

static void write_names(puddle_jw *w, const char *key, const std::vector<std::string> &names)
{
    puddle_jw_key(w, key);
    puddle_jw_array(w);
    for (auto &n : names)
        puddle_jw_string(w, n.c_str());
    puddle_jw_end_array(w);
}

static void parse_overrides(puddle_span v, std::vector<ChannelOverride> &out)
{
    puddle_span arr, item;
    out.clear();
    size_t cur = 0;
    if (!member(v, "overrides", &arr) || !arr.len || *arr.p != '[')
        return;
    while (puddle_json_array_next(arr, &cur, &item) == 1 && out.size() <= MAX_ROLES) {
        ChannelOverride o;
        if (get_int(item, "role", &o.role) && o.role >= 0) {
            get_names(item, "allow", o.allow);
            get_names(item, "deny", o.deny);
            out.push_back(std::move(o));
        }
    }
}

static void write_overrides(puddle_jw *w, const std::vector<ChannelOverride> &list)
{
    puddle_jw_key(w, "overrides");
    puddle_jw_array(w);
    for (auto &o : list) {
        puddle_jw_object(w);
        puddle_jw_num(w, "role", o.role);
        write_names(w, "allow", o.allow);
        write_names(w, "deny", o.deny);
        puddle_jw_end_object(w);
    }
    puddle_jw_end_array(w);
}

static bool get_flag(puddle_span obj, const char *key);
static bool get_flag_false(puddle_span obj, const char *key);

/* the pond's `everyone` and `shop` (protocol 13) */
static void parse_everyone(puddle_span pond, Pond &pd)
{
    puddle_span e, sh;
    pd.everyone_said = member(pond, "everyone", &e) && e.len && *e.p == '{' && get_names(e, "permissions", pd.everyone);
    if (!pd.everyone_said)
        pd.everyone.clear();
    pd.shop_payments = -1;
    if (member(pond, "shop", &sh) && sh.len && *sh.p == '{') {
        pd.shop_payments = get_flag(sh, "payments") ? 1 : 0;
        pd.shop_test = !get_flag_false(sh, "test");
    }
}

static void write_everyone(puddle_jw *w, const Pond &pd)
{
    if (pd.everyone_said) {
        puddle_jw_key(w, "everyone");
        puddle_jw_object(w);
        write_names(w, "permissions", pd.everyone);
        puddle_jw_end_object(w);
    }
    if (pd.shop_payments >= 0) {
        puddle_jw_key(w, "shop");
        puddle_jw_object(w);
        puddle_jw_flag(w, "payments", pd.shop_payments);
        puddle_jw_flag(w, "test", pd.shop_test);
        puddle_jw_end_object(w);
    }
}

/* "roles": [{id, name, color, hoist, permissions}] as /info says them, or a `role` event's */
static bool parse_role(puddle_span v, PondRole &r)
{
    if (!get_int(v, "id", &r.id) || r.id <= 0 || !get_text(v, "name", ROLE_NAME_MAX, 0, r.name) || r.name.empty())
        return false;
    std::string c;
    r.color.clear();
    if (get_text(v, "color", 7, 0, c) && c.size() == 7 && c[0] == '#' &&
        std::all_of(c.begin() + 1, c.end(), [](char x) { return (x >= '0' && x <= '9') || (x >= 'a' && x <= 'f'); }))
        r.color = c;
    puddle_span h, arr, item;
    r.hoist = member(v, "hoist", &h) && h.len == 4 && !memcmp(h.p, "true", 4);
    r.permissions.clear();
    size_t cur = 0;
    if (member(v, "permissions", &arr) && arr.len && *arr.p == '[')
        while (puddle_json_array_next(arr, &cur, &item) == 1 && r.permissions.size() < 32) {
            char buf[40];
            if (puddle_json_string(item, buf, sizeof buf) != 0 || !buf[0] || strlen(buf) > 32)
                continue;
            std::string name = buf;
            if (std::all_of(name.begin(), name.end(), [](char x) { return (x >= 'a' && x <= 'z') || x == '_'; }))
                r.permissions.push_back(std::move(name));
        }
    return true;
}

static void parse_roles(puddle_span all, Pond &pd)
{
    puddle_span arr, item;
    pd.roles.clear();
    size_t cur = 0;
    if (member(all, "roles", &arr) && arr.len && *arr.p == '[')
        while (puddle_json_array_next(arr, &cur, &item) == 1 && pd.roles.size() < MAX_ROLES) {
            PondRole r;
            if (parse_role(item, r))
                pd.roles.push_back(std::move(r));
        }
}

static void write_roles(puddle_jw *w, const Pond &pd)
{
    puddle_jw_key(w, "roles");
    puddle_jw_array(w);
    for (auto &r : pd.roles) {
        puddle_jw_object(w);
        puddle_jw_num(w, "id", r.id);
        puddle_jw_str(w, "name", r.name.c_str());
        puddle_jw_key(w, "color");
        if (r.color.empty())
            puddle_jw_null(w);
        else
            puddle_jw_string(w, r.color.c_str());
        puddle_jw_flag(w, "hoist", r.hoist);
        puddle_jw_key(w, "permissions");
        puddle_jw_array(w);
        for (auto &n : r.permissions)
            puddle_jw_string(w, n.c_str());
        puddle_jw_end_array(w);
        puddle_jw_end_object(w);
    }
    puddle_jw_end_array(w);
}

static bool parse_channel(puddle_span v, Channel &c)
{
    std::string kind;
    c.voice = get_text(v, "kind", 8, 0, kind) && kind == "voice"; /* anything else, or none, is text */
    c.restricted = get_ids(v, "roles", c.roles); /* null or none: open to everyone */
    parse_overrides(v, c.overrides);
    if (!c.voice || !get_text(v, "voice_server", 16, 0, c.voice_server))
        c.voice_server.clear();
    return get_int(v, "id", &c.id) && c.id > 0 && get_text(v, "name", CHANNEL_NAME_MAX, 0, c.name) && channel_name_ok(c.name) &&
           get_text(v, "topic", TOPIC_MAX_CHARS, 0, c.topic) && get_int(v, "position", &c.position);
}

static bool get_flag(puddle_span obj, const char *key)
{
    puddle_span v;
    return member(obj, key, &v) && v.len == 4 && !memcmp(v.p, "true", 4);
}

static bool get_flag_false(puddle_span obj, const char *key)
{
    puddle_span v;
    return member(obj, key, &v) && v.len == 5 && !memcmp(v.p, "false", 5);
}

/* Someone in a voice channel, as the Pond says it: {channel, member, slot, muted, deafened, camera} */
static bool parse_in_voice(puddle_span v, InVoice &out)
{
    out.muted = get_flag(v, "muted"), out.deafened = get_flag(v, "deafened"), out.camera = get_flag(v, "camera"),
    out.screen = get_flag(v, "screen");
    out.server_muted = get_flag(v, "server_muted"), out.speak = !get_flag_false(v, "speak"), out.video = !get_flag_false(v, "video");
    return get_int(v, "channel", &out.channel) && out.channel > 0 && get_text(v, "member", PUDDLE_USER_ID_LEN, 0, out.member) &&
           puddle_id_valid(out.member.c_str()) && get_int(v, "slot", &out.slot) && out.slot > 0 && out.slot <= 65535;
}

/* `who` came into a voice channel or changed how they are there: one channel at a time, so any other place of theirs goes */
static void set_in_voice(Pond &pd, const InVoice &who)
{
    pd.voice.erase(std::remove_if(pd.voice.begin(), pd.voice.end(), [&](const InVoice &v) { return v.member == who.member; }),
                   pd.voice.end());
    if (pd.voice.size() < 10000)
        pd.voice.push_back(who);
}

/* One file of a message, as the Pond says it (the Pond's docs/design.md, "Files"), written cleaned to `w`: false if it breaks a
 * rule (then the message's files are left out, and its words kept). */
static bool hex_id(const std::string &id)
{
    return id.size() == PUDDLE_POND_FILE_ID_LEN &&
           std::all_of(id.begin(), id.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); });
}

static bool clean_file(puddle_span v, puddle_jw *w)
{
    std::string id, name, mime, preview;
    int64_t size, n;
    if (!get_text(v, "id", PUDDLE_POND_FILE_ID_LEN, 0, id) || !hex_id(id) ||
        !get_text(v, "name", 255, 0, name) || name.empty() || name.size() > 255 || name.find_first_of("/\\") != std::string::npos ||
        name == "." || name == ".." || !get_int(v, "size", &size) || size < 1 || !get_text(v, "mime", 127, 0, mime))
        return false;
    if (mime.empty() || mime.find('/') == std::string::npos ||
        !std::all_of(mime.begin(), mime.end(), [](char c) { return isalnum((unsigned char)c) || strchr("/!#$&^_.+-", c); }))
        mime = "application/octet-stream";
    puddle_jw_object(w);
    puddle_jw_str(w, "id", id.c_str());
    puddle_jw_str(w, "name", name.c_str());
    puddle_jw_str(w, "mime", mime.c_str());
    puddle_jw_num(w, "size", size);
    int64_t fw, fh;
    if (get_int(v, "w", &fw) && get_int(v, "h", &fh) && fw > 0 && fh > 0 && fw <= 100000 && fh <= 100000) {
        puddle_jw_num(w, "w", fw);
        puddle_jw_num(w, "h", fh);
    }
    if (get_int(v, "duration_ms", &n) && n > 0)
        puddle_jw_num(w, "duration_ms", n);
    if (get_text(v, "preview", 1400, 0, preview) && !preview.empty() &&
        std::all_of(preview.begin(), preview.end(), [](char c) { return isalnum((unsigned char)c) || c == '+' || c == '/' || c == '='; }))
        puddle_jw_str(w, "preview", preview.c_str());
    /* protocol 17: a picture's smaller copy */
    std::string thumb;
    if (mime.compare(0, 6, "image/") == 0 && get_text(v, "thumb", PUDDLE_POND_FILE_ID_LEN, 0, thumb) && thumb != id &&
        hex_id(thumb) && get_int(v, "thumb_size", &n) && n > 0 && n <= PUDDLE_POND_THUMB_MAX) {
        puddle_jw_str(w, "thumb", thumb.c_str());
        puddle_jw_num(w, "thumb_size", n);
    }
    puddle_jw_end_object(w);
    return true;
}

/* A message's "files" cleaned into `out` ("" if it has none, or they break the rules). */
static void clean_files(puddle_span v, std::string &out)
{
    puddle_span arr, item;
    out.clear();
    if (!member(v, "files", &arr) || arr.len > 64 * 1024)
        return;
    char buf[32 * 1024];
    puddle_jw w;
    puddle_jw_init(&w, buf, sizeof buf);
    puddle_jw_array(&w);
    size_t cur = 0, n = 0;
    int r;
    while ((r = puddle_json_array_next(arr, &cur, &item)) == 1) {
        if (++n > PUDDLE_POND_FILES_MAX || !clean_file(item, &w))
            return;
    }
    puddle_jw_end_array(&w);
    size_t len = puddle_jw_finish(&w);
    if (r == 0 && n > 0 && len)
        out.assign(buf, len);
}

#define QUOTE_MAX 200       /* characters of a reply's quote (the Pond cuts to 200, then "…") */
#define REACTIONS_MAX 20    /* different emoji on a message */
#define REACTORS_MAX 1000   /* members kept for one emoji: enough to know whether we are one */
#define EMOJI_MAX_BYTES 32
#define MENTIONS_MAX 20

/* `reply`: {id, author, text, files?}, or {id, deleted: true}, cleaned into `out`; m.reply_to its id */
static void clean_reply(puddle_span v, Msg &m)
{
    puddle_span r;
    int64_t id, files;
    std::string author, text;
    if (!member(v, "reply", &r) || !get_int(r, "id", &id) || id < 1)
        return;
    puddle_jw w;
    char buf[QUOTE_MAX * 4 * 6 + 512];
    puddle_jw_init(&w, buf, sizeof buf);
    puddle_jw_object(&w);
    puddle_jw_num(&w, "id", id);
    if (get_flag(r, "deleted") || !get_text(r, "author", PUDDLE_USER_ID_LEN, 0, author) || !puddle_id_valid(author.c_str()) ||
        !get_text(r, "text", QUOTE_MAX + 1, 1, text)) {
        puddle_jw_flag(&w, "deleted", 1);
    } else {
        puddle_jw_str(&w, "author", author.c_str());
        puddle_jw_str(&w, "text", text.c_str());
        if (get_int(r, "files", &files) && files > 0 && files <= PUDDLE_POND_FILES_MAX)
            puddle_jw_num(&w, "files", files);
    }
    puddle_jw_end_object(&w);
    size_t n = puddle_jw_finish(&w);
    if (n) {
        m.reply.assign(buf, n);
        m.reply_to = id;
    }
}

/* One emoji as a reaction: 1 to 32 bytes of UTF-8 with no ASCII (the Pond's rule) */
static bool emoji_ok(const std::string &e)
{
    if (e.empty() || e.size() > EMOJI_MAX_BYTES)
        return false;
    for (unsigned char c : e)
        if (c < 0x80)
            return false;
    return true;
}

/* `reactions`: [{emoji, count, members}], cleaned into `out` ("" for none) */
static void clean_reactions(puddle_span v, std::string &out)
{
    puddle_span arr, item, ms, one;
    out.clear();
    if (!member(v, "reactions", &arr) || !arr.len || *arr.p != '[')
        return;
    std::string json = "[";
    size_t cur = 0, n = 0;
    std::set<std::string> seen;
    while (puddle_json_array_next(arr, &cur, &item) == 1 && n < REACTIONS_MAX) {
        std::string emoji;
        int64_t count;
        if (!get_text(item, "emoji", EMOJI_MAX_BYTES, 0, emoji) || !emoji_ok(emoji) || !seen.insert(emoji).second ||
            !get_int(item, "count", &count) || count < 1)
            continue;
        std::string who;
        size_t mc = 0, k = 0;
        char id[PUDDLE_USER_ID_LEN + 1];
        if (member(item, "members", &ms))
            while (puddle_json_array_next(ms, &mc, &one) == 1 && k < REACTORS_MAX)
                if (puddle_json_string(one, id, sizeof id) == 0 && puddle_id_valid(id)) {
                    who += std::string(k++ ? ",\"" : "\"") + id + "\"";
                }
        std::string e(emoji.size() * 6 + 8, '\0');
        puddle_jw ew;
        puddle_jw_init(&ew, e.data(), e.size());
        puddle_jw_string(&ew, emoji.c_str());
        e.resize(puddle_jw_finish(&ew));
        json += std::string(n++ ? "," : "") + "{\"emoji\":" + e + ",\"count\":" + std::to_string(count) + ",\"members\":[" + who + "]}";
    }
    if (n)
        out = json + "]";
}

/* `mentions`: {members?, roles?, everyone?}, cleaned into `out` ("" for none) */
static void clean_mentions(puddle_span v, std::string &out)
{
    puddle_span o, arr, one;
    out.clear();
    if (!member(v, "mentions", &o) || !o.len || *o.p != '{')
        return;
    std::string json;
    if (member(o, "members", &arr)) {
        std::string ids;
        size_t cur = 0, k = 0;
        char id[PUDDLE_USER_ID_LEN + 1];
        while (puddle_json_array_next(arr, &cur, &one) == 1 && k < MENTIONS_MAX)
            if (puddle_json_string(one, id, sizeof id) == 0 && puddle_id_valid(id))
                ids += std::string(k++ ? ",\"" : "\"") + id + "\"";
        if (k)
            json += "\"members\":[" + ids + "]";
    }
    std::vector<int64_t> roles;
    if (get_ids(o, "roles", roles) && !roles.empty()) {
        std::string ids;
        for (size_t i = 0; i < roles.size() && i < MENTIONS_MAX; i++)
            ids += (i ? "," : "") + std::to_string(roles[i]);
        json += std::string(json.empty() ? "" : ",") + "\"roles\":[" + ids + "]";
    }
    if (get_flag(o, "everyone"))
        json += std::string(json.empty() ? "" : ",") + "\"everyone\":true";
    if (!json.empty())
        out = "{" + json + "}";
}

/* Does a message's `mentions` name `me`, a role in `roles`, or everyone? */
static bool mentions_me(const std::string &mentions, const std::string &me, const std::vector<int64_t> &roles)
{
    if (mentions.empty() || me.empty())
        return false;
    puddle_span o = {mentions.data(), mentions.size()}, arr, one;
    if (get_flag(o, "everyone"))
        return true;
    char id[PUDDLE_USER_ID_LEN + 1];
    size_t cur = 0;
    if (member(o, "members", &arr))
        while (puddle_json_array_next(arr, &cur, &one) == 1)
            if (puddle_json_string(one, id, sizeof id) == 0 && me == id)
                return true;
    std::vector<int64_t> named;
    get_ids(o, "roles", named);
    for (int64_t r : named)
        if (std::find(roles.begin(), roles.end(), r) != roles.end())
            return true;
    return false;
}

static bool parse_message(puddle_span v, Msg &m, int64_t *channel)
{
    std::string author;
    if (!(get_int(v, "id", &m.id) && m.id > 0 && get_int(v, "channel", channel) && get_text(v, "author", PUDDLE_USER_ID_LEN, 0, author) &&
          puddle_id_valid(author.c_str()) && get_text(v, "text", PUDDLE_POND_TEXT_MAX, 1, m.text) && get_int(v, "ts", &m.ts)))
        return false;
    m.author = author;
    if (!get_int(v, "edited", &m.edited) || m.edited < 0)
        m.edited = 0;
    clean_files(v, m.files);
    clean_reply(v, m);
    clean_reactions(v, m.reactions);
    clean_mentions(v, m.mentions);
    return true;
}

/* "offer": {id, role} or null: a role the Pond offers us (sent to us alone, as a role_offer event too). */
static void parse_offer(puddle_span v, Pond &pd)
{
    puddle_span o;
    std::string role;
    pd.offer = 0, pd.offer_role.clear();
    if (member(v, "offer", &o) && *o.p == '{' && get_int(o, "id", &pd.offer) && pd.offer > 0 && get_text(o, "role", 16, 0, role) &&
        (role == "operator" || role == "administrator"))
        pd.offer_role = role;
    else
        pd.offer = 0;
}

/* The pond's "dms": {on, files_max} (protocol 8); a Pond that says nothing of them has none. */
/* The pond's "role_colors" (protocol 12): "enforced", or each member's own choice. */
static void parse_role_colors(puddle_span pond, Pond &pd)
{
    std::string v;
    pd.role_colors_enforced = get_text(pond, "role_colors", 16, 0, v) && v == "enforced";
}

static void parse_dms(puddle_span pond, Pond &pd)
{
    puddle_span d, on;
    pd.dms = -1, pd.dm_files_max = 0;
    if (!member(pond, "dms", &d) || !d.len || *d.p != '{' || !member(d, "on", &on))
        return;
    pd.dms = on.len == 4 && !memcmp(on.p, "true", 4) ? 1 : 0;
    if (!get_int(d, "files_max", &pd.dm_files_max) || pd.dm_files_max < 0)
        pd.dm_files_max = 0;
}

/* The pond's "files": {max_size} (a Pond that says nothing of files takes none). */
static void parse_files_max(puddle_span pond, Pond &pd)
{
    puddle_span f;
    if (!member(pond, "files", &f) || !get_int(f, "max_size", &pd.files_max) || pd.files_max < 0)
        pd.files_max = -1;
}

/* A picture as a Pond names one, {hash, mime, size} (the Pond's docs/design.md, "Pictures"), rewritten cleaned into `out`; false
 * if it is not one: a hash that is not 64 lower-case hex, a kind of image we do not take, or a size of nothing or over 1 MiB. */
static bool clean_picture(puddle_span v, std::string &out)
{
    std::string hash, mime;
    int64_t size;
    if (!v.len || *v.p != '{' || !get_text(v, "hash", 64, 0, hash) || hash.size() != 64 ||
        !std::all_of(hash.begin(), hash.end(), [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }) ||
        !get_text(v, "mime", 16, 0, mime) || !get_int(v, "size", &size) || size < 1 || size > PUDDLE_POND_PICTURE_MAX)
        return false;
    if (mime != "image/png" && mime != "image/jpeg" && mime != "image/gif" && mime != "image/webp")
        return false;
    out = "{\"hash\":\"" + hash + "\",\"mime\":\"" + mime + "\",\"size\":" + std::to_string(size) + "}";
    return true;
}

/* The pond's "icon" and "banner": each a picture, or null or missing for none. */
static void parse_icon(puddle_span pond, Pond &pd)
{
    puddle_span v;
    if (!member(pond, "icon", &v) || !clean_picture(v, pd.icon))
        pd.icon.clear();
    if (!member(pond, "banner", &v) || !clean_picture(v, pd.banner))
        pd.banner.clear();
}

/* {id, title, kind, updated}: as /info lists a page, or a `page` event says one */
static bool parse_page(puddle_span v, PondPage &pg)
{
    if (!get_int(v, "id", &pg.id) || pg.id <= 0 || !get_text(v, "title", PAGE_TITLE_MAX, 0, pg.title) || pg.title.empty() ||
        !get_text(v, "kind", 16, 0, pg.kind) || pg.kind.empty())
        return false;
    get_int(v, "updated", &pg.updated);
    pg.restricted = get_ids(v, "roles", pg.roles);
    return std::all_of(pg.kind.begin(), pg.kind.end(), [](char c) { return (c >= 'a' && c <= 'z') || c == '_'; });
}

static void parse_pages(puddle_span all, Pond &pd)
{
    puddle_span arr, item;
    pd.pages.clear();
    size_t cur = 0;
    if (member(all, "pages", &arr) && arr.len && *arr.p == '[')
        while (puddle_json_array_next(arr, &cur, &item) == 1 && pd.pages.size() < MAX_PAGES) {
            PondPage pg;
            if (parse_page(item, pg))
                pd.pages.push_back(std::move(pg));
        }
}

static void write_pages(puddle_jw *w, const Pond &pd)
{
    puddle_jw_key(w, "pages");
    puddle_jw_array(w);
    for (auto &pg : pd.pages) {
        puddle_jw_object(w);
        puddle_jw_num(w, "id", pg.id);
        puddle_jw_str(w, "title", pg.title.c_str());
        puddle_jw_str(w, "kind", pg.kind.c_str());
        puddle_jw_num(w, "updated", pg.updated);
        if (pg.restricted)
            write_ids(w, "roles", pg.roles);
        puddle_jw_end_object(w);
    }
    puddle_jw_end_array(w);
}

/* {"id", "profile", "joined"}: the profile is cleaned, or dropped if it can't be. */
static bool parse_member(puddle_ponds *p, puddle_span v, std::string &id, Member &m)
{
    puddle_span prof;
    if (!get_text(v, "id", PUDDLE_USER_ID_LEN, 0, id) || !puddle_id_valid(id.c_str()) || !get_int(v, "joined", &m.joined))
        return false;
    std::string role;
    m.role = get_text(v, "role", 16, 0, role) && (role == "operator" || role == "administrator") ? role : "member";
    puddle_span mu, until;
    m.muted = -1;
    if (member(v, "muted", &mu) && mu.len && *mu.p == '{') /* {"until": ms or null} */
        m.muted = member(mu, "until", &until) && get_int(mu, "until", &m.muted) && m.muted > 0 ? m.muted : 0;
    m.dms = !get_flag_false(v, "dms");
    m.role_color = get_flag(v, "role_color");
    get_ids(v, "roles", m.roles);
    m.profile.clear();
    if (p->clean && member(v, "profile", &prof) && *prof.p == '{') {
        std::string out(PUDDLE_PROFILE_JSON_MAX, '\0');
        if (p->clean(prof.p, prof.len, out.data(), out.size(), NULL, 0) == 0)
            m.profile = out.c_str();
    }
    return true;
}

/* What an Info answer says the Pond speaks. Both are optional: missing is protocol 1 with no features. A feature name that is
 * not 1 to 32 of a-z, 0-9, '_' and '-' is left out, as is anything past the first 64. */
static void parse_protocol(puddle_span all, Pond &pd)
{
    puddle_span arr, item;
    if (!get_int(all, "protocol", &pd.protocol) || pd.protocol < 1)
        pd.protocol = 1;
    pd.features.clear();
    if (!member(all, "features", &arr))
        return;
    size_t cur = 0;
    while (puddle_json_array_next(arr, &cur, &item) == 1 && pd.features.size() < MAX_FEATURES) {
        char name[FEATURE_MAX + 1];
        if (puddle_json_string(item, name, sizeof name) != 0 || !*name)
            continue;
        auto ok = [](char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-'; };
        if (std::all_of(name, name + strlen(name), ok))
            pd.features.push_back(name);
    }
}

static void parse_voice_servers(puddle_span all, Pond &pd)
{
    puddle_span arr, item;
    size_t cur = 0;
    pd.voice_servers.clear();
    if (!member(all, "voice_servers", &arr))
        return;
    while (puddle_json_array_next(arr, &cur, &item) == 1 && pd.voice_servers.size() < MAX_VOICE_SERVERS) {
        VoiceServer s;
        if (!get_text(item, "id", 16, 0, s.id) || s.id.empty())
            continue;
        if (!get_text(item, "address", 255, 0, s.address))
            s.address.clear();
        if (!get_text(item, "location", 6, 0, s.location))
            s.location.clear();
        pd.voice_servers.push_back(std::move(s));
    }
}

static void write_voice_servers(puddle_jw *w, const Pond &pd)
{
    puddle_jw_key(w, "voice_servers");
    puddle_jw_array(w);
    for (auto &s : pd.voice_servers) {
        puddle_jw_object(w);
        puddle_jw_str(w, "id", s.id.c_str());
        puddle_jw_str(w, "address", s.address.c_str());
        puddle_jw_str(w, "location", s.location.c_str());
        puddle_jw_end_object(w);
    }
    puddle_jw_end_array(w);
}

/* The pond, me and channels of an Info answer into `pd` (its id must match unless `pd` is new). */
/* `addresses` in a `pond`: {seq, list}. Taken only if it is newer than what is held, and whole: one that can't be read, or with
 * an address nobody could dial, changes nothing. */
/* A Pond's key chain as it says it, checked to be the Pond `id`'s: kept in `out`, with the keys it ends in. */
static bool read_chain(puddle_span v, const std::string &id, Pond &out)
{
    std::string text(PP_POND_CHAIN_MAX + 1, '\0');
    char why[200] = "";
    pp_pond_head head;
    if (puddle_json_string(v, text.data(), text.size()) != 0)
        return false;
    text.resize(strlen(text.c_str()));
    if (pp_pond_chain_verify(text.data(), text.size(), id.c_str(), &head, why, sizeof why) != 0) {
        puddle_log(PUDDLE_LOG_WARN, "ponds: the keys %s gave don't check out: %s", id.c_str(), why);
        return false;
    }
    char hex[65];
    puddle_hex_encode(head.sign_pub, 32, hex);
    out.key = hex;
    puddle_hex_encode(head.seal_pub, 32, hex);
    out.seal_key = hex;
    out.keys = std::move(text);
    return true;
}

/* May the keys in `now` (checked) take the place of those held of the same Pond? The same ones; or a chain that only adds to the
 * one held, so nobody who lacks the Pond's backup key can have made it. Where no chain was held yet, the first one told is
 * remembered: it begins with the key held, which the Pond's id is the hash of. */
static bool keys_follow(const Pond &held, const Pond &now)
{
    if (held.keys.empty())
        return !now.keys.empty() || (now.key == held.key && now.seal_key == held.seal_key);
    return pp_pond_chain_extends(held.keys.data(), held.keys.size(), now.keys.data(), now.keys.size()) == 1;
}

/* Take the keys in `now` if they may be. true if anything changed. */
static bool take_keys(Pond &held, const Pond &now)
{
    if (!keys_follow(held, now)) {
        puddle_log(PUDDLE_LOG_WARN, "ponds: %s gave keys that don't follow from the ones held; not believed", held.id.c_str());
        return false;
    }
    if (now.keys == held.keys)
        return false;
    if (now.key != held.key)
        puddle_log(PUDDLE_LOG_INFO, "ponds: %s has replaced its key, as its backup key approved", held.id.c_str());
    held.keys = now.keys, held.key = now.key, held.seal_key = now.seal_key;
    return true;
}

static void parse_addresses(puddle_span pond, Pond &pd)
{
    puddle_span a, list, item;
    int64_t seq;
    if (!member(pond, "addresses", &a) || !get_int(a, "seq", &seq) || seq <= pd.addr_seq || !member(a, "list", &list))
        return;
    std::vector<std::string> got;
    size_t cur = 0;
    int r;
    while ((r = puddle_json_array_next(list, &cur, &item)) == 1) {
        char t[PUDDLE_ADDR_MAX + 4];
        puddle_address pa;
        if (got.size() >= PUDDLE_POND_ADDRESSES_MAX || puddle_json_string(item, t, sizeof t) != 0 || puddle_address_parse(t, &pa) != 0)
            return;
        got.push_back(pa.address);
    }
    if (r != 0 || got.empty())
        return;
    pd.addr_seq = seq;
    pd.addresses = std::move(got);
}

static bool parse_info(puddle_ponds *p, const char *json, size_t len, Pond &pd, std::vector<Channel> &channels, std::string &me_id,
                       Member &me)
{
    puddle_span all = {json, len}, pond, mev, chans, item;
    std::string id;
    if (!puddle_json_valid_object(json, len) || !member(all, "pond", &pond) || !get_text(pond, "id", PUDDLE_USER_ID_LEN, 0, id) ||
        !puddle_id_valid(id.c_str()) || (!pd.id.empty() && id != pd.id) || !get_text(pond, "name", NAME_MAX_CHARS, 0, pd.name) ||
        !get_text(pond, "description", DESCRIPTION_MAX_CHARS, 1, pd.description) || !get_int(all, "cursor", &pd.cursor) ||
        pd.cursor < 0 || !member(all, "me", &mev) || !parse_member(p, mev, me_id, me) || !member(all, "channels", &chans))
        return false;
    pd.id = id;
    /* the Pond's keys, if it says them: the key its id is the hash of, or the one its chain ends in (pond#58), so they can't be
     * anyone else's */
    std::string key, seal;
    pd.key.clear(), pd.seal_key.clear(), pd.keys.clear();
    unsigned char pub[32];
    if (get_text(pond, "key", 64, 0, key)) {
        if (key.size() != 64 || puddle_hex_decode(key.c_str(), pub, 32) != 0)
            return false;
        pd.key = key;
    }
    if (get_text(pond, "seal_key", 64, 0, seal)) {
        unsigned char raw[32];
        if (seal.size() != 64 || puddle_hex_decode(seal.c_str(), raw, 32) != 0)
            return false;
        pd.seal_key = seal;
    }
    puddle_span keysv;
    if (member(pond, "keys", &keysv)) {
        Pond said;
        if (!read_chain(keysv, id, said) || said.key != pd.key || said.seal_key != pd.seal_key)
            return false;
        pd.keys = std::move(said.keys);
    } else if (!pd.key.empty()) {
        unsigned char h[32];
        char hid[PUDDLE_USER_ID_LEN + 8];
        puddle_sha256(pub, 32, h);
        if (puddle_base32_encode(h, 32, hid, sizeof hid) != PUDDLE_USER_ID_LEN || id != hid)
            return false;
    }
    parse_protocol(all, pd);
    parse_addresses(pond, pd);
    parse_files_max(pond, pd);
    parse_dms(pond, pd);
    parse_role_colors(pond, pd);
    parse_everyone(pond, pd);
    parse_icon(pond, pd);
    parse_offer(all, pd);
    parse_roles(all, pd);
    parse_pages(all, pd);
    parse_voice_servers(all, pd);
    pd.voice.clear();
    puddle_span voice;
    size_t vcur = 0;
    if (member(all, "voice", &voice)) /* who is in which voice channel now (protocol 4) */
        while (puddle_json_array_next(voice, &vcur, &item) == 1) {
            InVoice iv;
            if (parse_in_voice(item, iv))
                set_in_voice(pd, iv);
        }
    size_t cur = 0;
    int r;
    while ((r = puddle_json_array_next(chans, &cur, &item)) == 1) {
        Channel c;
        if (!parse_channel(item, c) || channels.size() >= MAX_CHANNELS)
            return false;
        channels.push_back(std::move(c));
    }
    return r == 0;
}

static void sort_channels(std::vector<Channel> &cs)
{
    std::stable_sort(cs.begin(), cs.end(), [](const Channel &a, const Channel &b) {
        return a.position != b.position ? a.position < b.position : a.id < b.id;
    });
}

static Channel *find_channel(Pond &pd, int64_t id)
{
    for (auto &c : pd.channels)
        if (c.id == id)
            return &c;
    return nullptr;
}

/* Add `m` to the channel's newest messages, if it is newer than what is held (it may already be there: a message we sent
 * arrives again as an event). */
static bool append(Channel &c, Msg m)
{
    if (!c.recent.empty() && m.id <= c.recent.back().id)
        return false;
    c.recent.push_back(std::move(m));
    while (c.recent.size() > PUDDLE_POND_CACHE) {
        c.recent.pop_front();
        c.complete = false;
    }
    return true;
}

/* An edit of a message that is kept (protocol 14): it takes the place of what is held of it. false if it is not held. */
static bool replace_message(Channel &c, Msg m)
{
    for (auto &held : c.recent)
        if (held.id == m.id) {
            if (held.author != m.author)
                return false; /* not the same message: the Pond would never say so */
            held = std::move(m);
            return true;
        }
    return false;
}

/* Protocol 15: the replies held to message `id` quote it as it reads now (`m`), or (null) say it is gone */
static bool requote(Channel &c, int64_t id, const Msg *m)
{
    bool changed = false;
    for (auto &held : c.recent) {
        if (held.reply_to != id)
            continue;
        char buf[QUOTE_MAX * 4 * 6 + 512];
        puddle_jw w;
        puddle_jw_init(&w, buf, sizeof buf);
        puddle_jw_object(&w);
        puddle_jw_num(&w, "id", id);
        if (!m) {
            puddle_jw_flag(&w, "deleted", 1);
        } else {
            std::string text = m->text;
            size_t chars = 0, at = 0;
            for (; at < text.size(); at++)
                if (((unsigned char)text[at] & 0xC0) != 0x80 && chars++ == QUOTE_MAX)
                    break;
            if (at < text.size())
                text = text.substr(0, at) + "\xE2\x80\xA6";
            puddle_jw_str(&w, "author", m->author.c_str());
            puddle_jw_str(&w, "text", text.c_str());
            size_t files = 0, cur = 0;
            puddle_span arr = {m->files.data(), m->files.size()}, item;
            while (!m->files.empty() && puddle_json_array_next(arr, &cur, &item) == 1)
                files++;
            if (files)
                puddle_jw_num(&w, "files", (int64_t)files);
        }
        puddle_jw_end_object(&w);
        size_t n = puddle_jw_finish(&w);
        if (n && held.reply != std::string(buf, n)) {
            held.reply.assign(buf, n);
            changed = true;
        }
    }
    return changed;
}

/* Protocol 15: a message's reactions as they are now ({id, channel, reactions}), in place of what is held. */
static bool set_reactions(Channel &c, int64_t id, const std::string &reactions)
{
    for (auto &held : c.recent)
        if (held.id == id) {
            if (held.reactions == reactions)
                return false;
            held.reactions = reactions;
            return true;
        }
    return false;
}

/* A message deleted (protocol 14): no longer kept. Its files are let go by the fetcher, as for any message no longer kept. */
static bool drop_message(Channel &c, int64_t id)
{
    for (auto it = c.recent.begin(); it != c.recent.end(); ++it)
        if (it->id == id) {
            c.recent.erase(it);
            return true;
        }
    return false;
}

/* ---------------------------------------------------------------- keeping it on disk */

static void write_profile(puddle_jw *w, const std::string &profile)
{
    if (profile.empty())
        puddle_jw_null(w);
    else
        puddle_jw_raw(w, profile.c_str(), profile.size());
}

static void write_member(puddle_jw *w, const std::string &id, const Member &m)
{
    puddle_jw_object(w);
    puddle_jw_str(w, "id", id.c_str());
    if (!m.dms)
        puddle_jw_flag(w, "dms", 0);
    if (m.role_color)
        puddle_jw_flag(w, "role_color", 1);
    puddle_jw_key(w, "profile");
    write_profile(w, m.profile);
    puddle_jw_num(w, "joined", m.joined);
    puddle_jw_str(w, "role", m.role.c_str());
    write_ids(w, "roles", m.roles);
    puddle_jw_key(w, "muted");
    if (m.muted < 0) {
        puddle_jw_null(w);
    } else {
        puddle_jw_object(w);
        puddle_jw_key(w, "until");
        if (m.muted == 0)
            puddle_jw_null(w);
        else
            puddle_jw_int(w, m.muted);
        puddle_jw_end_object(w);
    }
    puddle_jw_end_object(w);
}

static void write_channel(puddle_jw *w, const Channel &c)
{
    puddle_jw_object(w);
    puddle_jw_num(w, "id", c.id);
    puddle_jw_str(w, "name", c.name.c_str());
    puddle_jw_str(w, "topic", c.topic.c_str());
    puddle_jw_num(w, "position", c.position);
    if (c.voice)
        puddle_jw_str(w, "kind", "voice");
    if (!c.voice_server.empty())
        puddle_jw_str(w, "voice_server", c.voice_server.c_str());
    if (c.restricted)
        write_ids(w, "roles", c.roles);
    if (!c.overrides.empty())
        write_overrides(w, c.overrides);
    puddle_jw_end_object(w);
}

/* With `files`, each of the message's files is written by it (the owner's routes add what is here of each); without, as kept. */
static void write_message(puddle_jw *w, int64_t channel, const Msg &m, const puddle_pond_file_writer *files = nullptr)
{
    puddle_jw_object(w);
    puddle_jw_num(w, "id", m.id);
    puddle_jw_num(w, "channel", channel);
    puddle_jw_str(w, "author", m.author.c_str());
    puddle_jw_str(w, "text", m.text.c_str());
    puddle_jw_num(w, "ts", m.ts);
    if (m.edited > 0)
        puddle_jw_num(w, "edited", m.edited);
    if (!m.reply.empty()) {
        puddle_jw_key(w, "reply");
        puddle_jw_raw(w, m.reply.c_str(), m.reply.size());
    }
    if (!m.reactions.empty()) {
        puddle_jw_key(w, "reactions");
        puddle_jw_raw(w, m.reactions.c_str(), m.reactions.size());
    }
    if (!m.mentions.empty()) {
        puddle_jw_key(w, "mentions");
        puddle_jw_raw(w, m.mentions.c_str(), m.mentions.size());
    }
    if (!m.files.empty()) {
        puddle_jw_key(w, "files");
        if (!files) {
            puddle_jw_raw(w, m.files.c_str(), m.files.size());
        } else {
            puddle_span arr = {m.files.data(), m.files.size()}, item;
            size_t cur = 0;
            puddle_jw_array(w);
            while (puddle_json_array_next(arr, &cur, &item) == 1)
                files->write(files->user, w, channel, m.id, item.p, item.len);
            puddle_jw_end_array(w);
        }
    }
    puddle_jw_end_object(w);
}

/* Build JSON with `fn` into a buffer that grows until it fits. "" if it never does. */
template <typename F> static std::string build(size_t guess, F fn)
{
    for (size_t cap = guess; cap <= FILE_MAX; cap *= 4) {
        std::string buf(cap, '\0');
        puddle_jw w;
        puddle_jw_init(&w, buf.data(), cap);
        fn(&w);
        size_t n = puddle_jw_finish(&w);
        if (n) {
            buf.resize(n);
            return buf;
        }
    }
    return "";
}

static std::string pond_dir(puddle_ponds *p, const std::string &id)
{
    return puddle_pond_folder(p->storage, id.c_str());
}

static bool save_file(puddle_ponds *p, const std::string &id, const std::string &name, const std::string &data)
{
    std::string f = pond_dir(p, id) + "/" + name;
    if (puddle_blob_put(p->storage, f.c_str(), data.data(), data.size()) != 0) {
        puddle_log(PUDDLE_LOG_WARN, "ponds: cannot write %s", f.c_str());
        return false;
    }
    return true;
}

static bool read_file(puddle_ponds *p, const std::string &path, std::string &out)
{
    char *data;
    size_t len;
    if (puddle_blob_get(p->storage, path.c_str(), FILE_MAX, &data, &len) != 0)
        return false;
    out.assign(data, len);
    free(data);
    return true;
}

static void write_protocol(puddle_jw *w, const Pond &pd)
{
    puddle_jw_num(w, "protocol", pd.protocol);
    puddle_jw_key(w, "features");
    puddle_jw_array(w);
    for (auto &f : pd.features)
        puddle_jw_string(w, f.c_str());
    puddle_jw_end_array(w);
}

static void write_offer(puddle_jw *w, const Pond &pd)
{
    puddle_jw_key(w, "offer");
    if (!pd.offer) {
        puddle_jw_null(w);
        return;
    }
    puddle_jw_object(w);
    puddle_jw_num(w, "id", pd.offer);
    puddle_jw_str(w, "role", pd.offer_role.c_str());
    puddle_jw_end_object(w);
}

static void write_dms(puddle_jw *w, const Pond &pd)
{
    if (pd.dms < 0)
        return;
    puddle_jw_key(w, "dms");
    puddle_jw_object(w);
    puddle_jw_flag(w, "on", pd.dms);
    puddle_jw_num(w, "files_max", pd.dm_files_max);
    puddle_jw_end_object(w);
}

static void write_files_max(puddle_jw *w, const Pond &pd)
{
    if (pd.files_max < 0)
        return;
    puddle_jw_key(w, "files");
    puddle_jw_object(w);
    puddle_jw_num(w, "max_size", pd.files_max);
    puddle_jw_end_object(w);
}

/* pond.json: the Info shape, with what only we know of it. */
static void save_pond(puddle_ponds *p, const Pond &pd)
{
    std::string data = build(4096 + pd.keys.size() * 2 + pd.channels.size() * 2048, [&](puddle_jw *w) {
        puddle_jw_object(w);
        puddle_jw_key(w, "pond");
        puddle_jw_object(w);
        puddle_jw_str(w, "id", pd.id.c_str());
        puddle_jw_str(w, "name", pd.name.c_str());
        puddle_jw_str(w, "description", pd.description.c_str());
        if (!pd.key.empty())
            puddle_jw_str(w, "key", pd.key.c_str());
        if (!pd.seal_key.empty())
            puddle_jw_str(w, "seal_key", pd.seal_key.c_str());
        if (!pd.keys.empty())
            puddle_jw_str(w, "keys", pd.keys.c_str());
        if (pd.addr_seq > 0) {
            puddle_jw_key(w, "addresses");
            puddle_jw_object(w);
            puddle_jw_num(w, "seq", pd.addr_seq);
            puddle_jw_key(w, "list");
            puddle_jw_array(w);
            for (auto &a : pd.addresses)
                puddle_jw_string_n(w, a.data(), a.size());
            puddle_jw_end_array(w);
            puddle_jw_end_object(w);
        }
        write_files_max(w, pd);
        write_dms(w, pd);
        if (pd.role_colors_enforced)
            puddle_jw_str(w, "role_colors", "enforced");
        write_everyone(w, pd);
        if (!pd.icon.empty()) {
            puddle_jw_key(w, "icon");
            puddle_jw_raw(w, pd.icon.c_str(), pd.icon.size());
        }
        if (!pd.banner.empty()) {
            puddle_jw_key(w, "banner");
            puddle_jw_raw(w, pd.banner.c_str(), pd.banner.size());
        }
        puddle_jw_end_object(w);
        puddle_jw_key(w, "me");
        auto me = pd.members.find(pd.me);
        write_member(w, pd.me, me != pd.members.end() ? me->second : Member());
        puddle_jw_key(w, "channels");
        puddle_jw_array(w);
        for (auto &c : pd.channels)
            write_channel(w, c);
        puddle_jw_end_array(w);
        puddle_jw_num(w, "cursor", pd.cursor);
        write_protocol(w, pd);
        write_voice_servers(w, pd);
        write_offer(w, pd);
        write_roles(w, pd);
        write_pages(w, pd);
        puddle_jw_str(w, "address", pd.address.c_str());
        puddle_jw_num(w, "joined", pd.joined);
        if (!pd.unlock.empty()) {
            puddle_jw_str(w, "unlock", pd.unlock.c_str());
            puddle_jw_str(w, "unlock_kid", pd.unlock_kid.c_str());
        }
        puddle_jw_key(w, "filled");
        puddle_jw_array(w);
        for (auto &c : pd.channels)
            if (c.filled) {
                puddle_jw_object(w);
                puddle_jw_num(w, "id", c.id);
                puddle_jw_flag(w, "complete", c.complete);
                puddle_jw_end_object(w);
            }
        puddle_jw_end_array(w);
        puddle_jw_key(w, "mentioned"); /* protocol 15: messages mentioning us, not yet seen, by channel */
        puddle_jw_array(w);
        for (auto &[cid, n] : pd.mentioned)
            if (n > 0 && std::any_of(pd.channels.begin(), pd.channels.end(), [&](const Channel &c) { return c.id == cid; })) {
                puddle_jw_object(w);
                puddle_jw_num(w, "id", cid);
                puddle_jw_num(w, "count", n);
                puddle_jw_end_object(w);
            }
        puddle_jw_end_array(w);
        puddle_jw_end_object(w);
    });
    if (!data.empty())
        save_file(p, pd.id, "pond.json", data);
}

static void save_members(puddle_ponds *p, const Pond &pd)
{
    std::string data;
    for (auto &[id, m] : pd.members) {
        std::string line = build(m.profile.size() + 256, [&](puddle_jw *w) { write_member(w, id, m); });
        data += line + "\n";
    }
    save_file(p, pd.id, "members.jsonl", data);
}

static void save_channel(puddle_ponds *p, const Pond &pd, const Channel &c)
{
    std::string data;
    for (auto &m : c.recent)
        data += build(m.text.size() * 2 + m.files.size() + m.reply.size() + m.reactions.size() + m.mentions.size() + 256,
                      [&](puddle_jw *w) { write_message(w, c.id, m); }) + "\n";
    save_file(p, pd.id, std::to_string(c.id) + ".jsonl", data);
}

static void forget_channel_file(puddle_ponds *p, const Pond &pd, int64_t channel)
{
    puddle_blob_remove(p->storage, (pond_dir(p, pd.id) + "/" + std::to_string(channel) + ".jsonl").c_str());
}

/* Each line of a .jsonl file that is a JSON object. */
template <typename F> static void each_line(const std::string &data, F fn)
{
    size_t at = 0;
    while (at < data.size()) {
        size_t nl = data.find('\n', at);
        if (nl == std::string::npos)
            nl = data.size();
        if (nl > at && puddle_json_valid_object(data.data() + at, nl - at))
            fn(puddle_span{data.data() + at, nl - at});
        at = nl + 1;
    }
}

/* `folder`: ponds/<its id>, or with the history key ponds/<the tag of its id> (puddle_pond_folder) */
static void load_one(puddle_ponds *p, const std::string &folder)
{
    std::string data, id = folder.substr(folder.rfind('/') + 1); /* in messages until the id is read */
    if (!read_file(p, folder + "/pond.json", data))
        return;
    Pond pd;
    Member me;
    std::vector<Channel> channels;
    puddle_span all = {data.data(), data.size()}, filled, item;
    if (!parse_info(p, data.data(), data.size(), pd, channels, pd.me, me) || pond_dir(p, pd.id) != folder ||
        !get_text(all, "address", PUDDLE_ADDR_MAX, 0, pd.address)) {
        puddle_log(PUDDLE_LOG_WARN, "ponds: %s/pond.json is damaged; leaving it out", id.c_str());
        return;
    }
    if (pd.key.empty() || pd.seal_key.empty()) { /* joined before Ponds sealed (spec/09): nothing can be sent to it */
        puddle_log(PUDDLE_LOG_WARN, "ponds: %s was joined before Ponds had sealing keys; join it again with a new invite", id.c_str());
        return;
    }
    get_int(all, "joined", &pd.joined);
    if (!get_text(all, "unlock", 64, 0, pd.unlock) || !get_text(all, "unlock_kid", 32, 0, pd.unlock_kid))
        pd.unlock.clear(), pd.unlock_kid.clear();
    pd.channels = std::move(channels);
    pd.members[pd.me] = me;
    if (member(all, "filled", &filled)) {
        size_t cur = 0;
        while (puddle_json_array_next(filled, &cur, &item) == 1) {
            int64_t cid;
            puddle_span v;
            Channel *c = get_int(item, "id", &cid) ? find_channel(pd, cid) : nullptr;
            if (c) {
                c->filled = true;
                c->complete = member(item, "complete", &v) && v.len == 4 && !memcmp(v.p, "true", 4);
            }
        }
    }
    if (member(all, "mentioned", &filled)) {
        size_t cur = 0;
        while (puddle_json_array_next(filled, &cur, &item) == 1) {
            int64_t cid, n;
            if (get_int(item, "id", &cid) && get_int(item, "count", &n) && n > 0 && find_channel(pd, cid))
                pd.mentioned[cid] = std::min<int64_t>(n, 1000000);
        }
    }
    if (read_file(p, folder + "/members.jsonl", data))
        each_line(data, [&](puddle_span v) {
            std::string mid;
            Member m;
            if (parse_member(p, v, mid, m))
                pd.members[mid] = m;
        });
    for (auto &c : pd.channels)
        if (c.filled && read_file(p, folder + "/" + std::to_string(c.id) + ".jsonl", data))
            each_line(data, [&](puddle_span v) {
                Msg m;
                int64_t ch;
                if (parse_message(v, m, &ch) && ch == c.id)
                    append(c, std::move(m));
            });
    sort_channels(pd.channels);
    std::string key = pd.id;
    p->ponds[key] = std::move(pd);
}

/* ---------------------------------------------------------------- the store */

puddle_ponds *puddle_ponds_open(const char *data_dir, puddle_pond_profile_clean clean, char *err, size_t errlen)
{
    puddle_storage *st = puddle_storage_open_files(data_dir, err, errlen);
    if (!st)
        return NULL;
    puddle_ponds *p = puddle_ponds_open_with(st, clean, err, errlen);
    if (!p)
        puddle_storage_close(st);
    else
        p->owned = st;
    return p;
}

std::string puddle_pond_folder(puddle_storage *st, const char *pond_id)
{
    char tag[PUDDLE_TAG_LEN + 1];
    std::string legacy = std::string("ponds/") + pond_id;
    if (puddle_storage_tag(st, "pond", pond_id, tag) != 0)
        return legacy;
    std::string tagged = std::string("ponds/") + tag;
    if (puddle_blob_exists(st, tagged.c_str()) != 2 && puddle_blob_exists(st, legacy.c_str()) == 2)
        return legacy; /* not moved yet (an upgrade that failed: storage/migrate.h): used where it is */
    return tagged;
}

int puddle_ponds_legacy_count(puddle_storage *st)
{
    int n = 0;
    puddle_blob_list(
        st, "ponds",
        [](void *u, const char *name, int is_folder) {
            *(int *)u += is_folder && puddle_id_valid(name);
            return 0;
        },
        &n);
    return n;
}

int puddle_ponds_move_legacy(puddle_storage *st, int (*step)(void *ctx), void *ctx)
{
    if (!puddle_storage_keyed(st))
        return -1;
    std::vector<std::string> ids;
    puddle_blob_list(
        st, "ponds",
        [](void *u, const char *name, int is_folder) {
            if (is_folder && puddle_id_valid(name))
                ((std::vector<std::string> *)u)->push_back(name);
            return 0;
        },
        &ids);
    for (const auto &id : ids) {
        char tag[PUDDLE_TAG_LEN + 1];
        if (puddle_storage_tag(st, "pond", id.c_str(), tag) != 0)
            return -1;
        std::string from = "ponds/" + id, to = std::string("ponds/") + tag;
        if (puddle_blob_exists(st, to.c_str()) == 2) { /* there by its tag already (joined again since): that one is newer */
            if (puddle_blob_remove_all(st, from.c_str()) != 0)
                return -1;
        } else if (puddle_blob_move(st, from.c_str(), to.c_str()) != 0) {
            return -1;
        }
        if (step && step(ctx))
            return 1;
    }
    return 0;
}

puddle_ponds *puddle_ponds_open_with(puddle_storage *storage, puddle_pond_profile_clean clean, char *, size_t)
{
    puddle_ponds *p = new puddle_ponds();
    p->storage = storage;
    p->clean = clean;
    std::vector<std::string> names; /* each Pond's folder: by its id, or by its id's tag */
    puddle_blob_list(
        storage, p->dir.c_str(),
        [](void *u, const char *name, int is_folder) {
            if (is_folder)
                ((std::vector<std::string> *)u)->push_back(name);
            return 0;
        },
        &names);
    for (auto &name : names)
        load_one(p, p->dir + "/" + name);
    return p;
}

void puddle_ponds_close(puddle_ponds *p)
{
    if (p)
        puddle_storage_close(p->owned);
    delete p;
}

int puddle_ponds_ids(puddle_ponds *p, char (**ids)[PUDDLE_USER_ID_LEN + 1], size_t *n)
{
    std::lock_guard<std::mutex> g(p->mu);
    *n = p->ponds.size();
    *ids = (char(*)[PUDDLE_USER_ID_LEN + 1])calloc(*n ? *n : 1, sizeof **ids);
    if (!*ids)
        return -1;
    size_t i = 0;
    for (auto &[id, pd] : p->ponds)
        snprintf((*ids)[i++], sizeof **ids, "%s", id.c_str());
    return 0;
}

int puddle_ponds_conn(puddle_ponds *p, const char *id, puddle_pond_conn *out)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    if (!out)
        return 0;
    if (puddle_address_parse(it->second.address.c_str(), &out->address) != 0)
        return -1;
    snprintf(out->id, sizeof out->id, "%s", id);
    out->cursor = it->second.cursor;
    if (puddle_hex_decode(it->second.key.c_str(), out->key, 32) != 0 || puddle_hex_decode(it->second.seal_key.c_str(), out->seal_key, 32) != 0)
        return -1;
    return 0;
}

size_t puddle_ponds_other_addresses(puddle_ponds *p, const char *id, int better, puddle_address out[PUDDLE_POND_ADDRESSES_MAX])
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    size_t n = 0;
    if (it == p->ponds.end())
        return 0;
    for (const std::string &a : it->second.addresses) {
        if (a == it->second.address) {
            if (better)
                break;
            continue;
        }
        if (n < PUDDLE_POND_ADDRESSES_MAX && puddle_address_parse(a.c_str(), &out[n]) == 0)
            n++;
    }
    return n;
}

int puddle_ponds_key_changed(puddle_ponds *p, const char *id, const char *json, size_t len)
{
    puddle_span all = {json, len}, v;
    Pond said;
    std::string e;
    if (!json || !puddle_json_valid_object(json, len) || !get_text(all, "error", 32, 0, e) || e != "key_changed" || !member(all, "keys", &v))
        return -1;
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end() || !read_chain(v, it->second.id, said))
        return -1;
    const std::string was = it->second.key;
    if (!take_keys(it->second, said))
        return -1;
    save_pond(p, it->second);
    p->version++;
    return it->second.key != was ? 0 : -1;
}

int puddle_ponds_moved(puddle_ponds *p, const char *id, const puddle_address *addr)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    if (it->second.address == addr->address)
        return 0;
    it->second.address = addr->address;
    save_pond(p, it->second);
    p->version++;
    return 0;
}

int puddle_ponds_add(puddle_ponds *p, const puddle_address *addr, const unsigned char link_key[32], const char *info, size_t len,
                     char id_out[PUDDLE_USER_ID_LEN + 1])
{
    Pond pd;
    Member me;
    std::vector<Channel> channels;
    char want[65];
    puddle_hex_encode(link_key, 32, want);
    if (!parse_info(p, info, len, pd, channels, pd.me, me) || pd.key.empty() || pd.seal_key != want)
        return -1; /* the invite named the Pond by its sealing key: an answer with another is someone else's */
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(pd.id);
    if (it != p->ponds.end() && !keys_follow(it->second, pd))
        return -1; /* not the Pond we are in, whatever it says */
    if (it != p->ponds.end()) { /* joined again: keep what is held of channels that are still there */
        for (auto &c : channels)
            if (Channel *old = find_channel(it->second, c.id))
                c.recent = std::move(old->recent), c.filled = old->filled, c.complete = old->complete;
        pd.members = std::move(it->second.members);
    }
    if (it != p->ponds.end() && it->second.addr_seq > pd.addr_seq)
        pd.addr_seq = it->second.addr_seq, pd.addresses = it->second.addresses;
    if (it != p->ponds.end())
        pd.unlock = it->second.unlock, pd.unlock_kid = it->second.unlock_kid;
    pd.address = addr->address;
    pd.joined = puddle_wall_ms();
    pd.channels = std::move(channels);
    sort_channels(pd.channels);
    pd.members[pd.me] = me;
    snprintf(id_out, PUDDLE_USER_ID_LEN + 1, "%s", pd.id.c_str());
    save_pond(p, pd);
    save_members(p, pd);
    p->ponds[pd.id] = std::move(pd);
    p->version++;
    return 0;
}

/* The channels we may see now, whole (from /info, or a `channels` event): what is held of each one still here is kept (unless
 * `reset`), and the rest forgotten, with who was in their voice. */
static void replace_channels(puddle_ponds *p, Pond &pd, std::vector<Channel> channels, bool reset)
{
    for (auto &c : channels) {
        Channel *old = find_channel(pd, c.id);
        if (old && !reset)
            c.recent = std::move(old->recent), c.filled = old->filled, c.complete = old->complete;
    }
    for (auto &c : pd.channels)
        if (reset || !std::any_of(channels.begin(), channels.end(), [&](const Channel &n) { return n.id == c.id; }))
            forget_channel_file(p, pd, c.id);
    pd.voice.erase(std::remove_if(pd.voice.begin(), pd.voice.end(),
                                  [&](const InVoice &v) {
                                      return !std::any_of(channels.begin(), channels.end(), [&](const Channel &c) { return c.id == v.channel; });
                                  }),
                   pd.voice.end());
    pd.channels = std::move(channels);
    sort_channels(pd.channels);
}

int puddle_ponds_info(puddle_ponds *p, const char *id, const char *info, size_t len, int reset)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    Pond &pd = it->second, fresh;
    fresh.id = pd.id;
    Member me;
    std::vector<Channel> channels;
    if (!parse_info(p, info, len, fresh, channels, fresh.me, me) || fresh.me != pd.me)
        return -1;
    if (!keys_follow(pd, fresh))
        return -1; /* its key only changes as its chain says (pond#58) */
    take_keys(pd, fresh);
    if (fresh.addr_seq > pd.addr_seq)
        pd.addr_seq = fresh.addr_seq, pd.addresses = std::move(fresh.addresses);
    replace_channels(p, pd, std::move(channels), reset);
    pd.name = fresh.name;
    pd.description = fresh.description;
    if (fresh.protocol != pd.protocol || fresh.features != pd.features)
        puddle_log(PUDDLE_LOG_INFO, "ponds: %s now speaks protocol %lld", pd.id.c_str(), (long long)fresh.protocol);
    pd.protocol = fresh.protocol;
    pd.features = std::move(fresh.features);
    pd.files_max = fresh.files_max;
    pd.dms = fresh.dms, pd.dm_files_max = fresh.dm_files_max;
    pd.role_colors_enforced = fresh.role_colors_enforced;
    pd.everyone = fresh.everyone, pd.everyone_said = fresh.everyone_said;
    pd.shop_payments = fresh.shop_payments, pd.shop_test = fresh.shop_test;
    pd.icon = fresh.icon;
    pd.banner = fresh.banner;
    pd.pages = std::move(fresh.pages);
    pd.voice_servers = std::move(fresh.voice_servers);
    pd.offer = fresh.offer, pd.offer_role = fresh.offer_role;
    pd.voice = std::move(fresh.voice); /* who is in voice now: /info always says it whole */
    pd.roles = std::move(fresh.roles);
    if (reset) /* otherwise the events since our cursor are still to come, and say what changed */
        pd.cursor = fresh.cursor;
    pd.members[pd.me] = me;
    save_pond(p, pd);
    p->version++;
    return 0;
}

int puddle_ponds_members(puddle_ponds *p, const char *id, const char *json, size_t len)
{
    puddle_span all = {json, len}, arr, item;
    if (!puddle_json_valid_object(json, len) || !member(all, "members", &arr))
        return -1;
    std::map<std::string, Member> members;
    size_t cur = 0;
    int r;
    while ((r = puddle_json_array_next(arr, &cur, &item)) == 1) {
        std::string mid;
        Member m;
        if (!parse_member(p, item, mid, m))
            return -1;
        members[mid] = m;
    }
    if (r != 0)
        return -1;
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    it->second.members = std::move(members);
    save_members(p, it->second);
    p->version++;
    return 0;
}

int puddle_ponds_history(puddle_ponds *p, const char *id, int64_t channel, int64_t before, const char *json, size_t len, int asked)
{
    puddle_span all = {json, len}, arr, item;
    if (!puddle_json_valid_object(json, len) || !member(all, "messages", &arr))
        return -1;
    std::vector<Msg> page; /* newest first */
    size_t cur = 0;
    int r;
    while ((r = puddle_json_array_next(arr, &cur, &item)) == 1) {
        Msg m;
        int64_t ch;
        if (!parse_message(item, m, &ch) || ch != channel || (!page.empty() && m.id >= page.back().id) || (before && m.id >= before))
            return -1;
        page.push_back(std::move(m));
    }
    if (r != 0)
        return -1;
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    Channel *c = it == p->ponds.end() ? nullptr : find_channel(it->second, channel);
    if (!c)
        return -1;
    bool joins = before == 0 || (c->filled && !c->recent.empty() && before == c->recent.front().id);
    if (!joins)
        return 0; /* a page from further back than what is held: only shown, not kept */
    if (before == 0) { /* the newest: what is held is replaced, apart from anything newer than the page that came meanwhile */
        std::deque<Msg> newer;
        for (auto &m : c->recent)
            if (page.empty() || m.id > page.front().id)
                newer.push_back(m);
        c->recent.clear();
        for (auto m = page.rbegin(); m != page.rend(); ++m)
            c->recent.push_back(*m);
        for (auto &m : newer)
            append(*c, m);
        c->filled = true;
        c->complete = (int)page.size() < asked;
    } else {
        for (auto &m : page) {
            if (c->recent.size() >= PUDDLE_POND_CACHE)
                break;
            c->recent.push_front(m);
        }
        c->complete = (int)page.size() < asked && c->recent.size() < PUDDLE_POND_CACHE;
    }
    while (c->recent.size() > PUDDLE_POND_CACHE)
        c->recent.pop_front(), c->complete = false;
    save_channel(p, it->second, *c);
    save_pond(p, it->second);
    p->version++;
    return 0;
}

int puddle_ponds_sent(puddle_ponds *p, const char *id, const char *json, size_t len)
{
    Msg m;
    int64_t ch;
    if (!puddle_json_valid_object(json, len) || !parse_message(puddle_span{json, len}, m, &ch))
        return -1;
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    Channel *c = it == p->ponds.end() ? nullptr : find_channel(it->second, ch);
    if (!c)
        return -1;
    if (c->filled && append(*c, m)) {
        save_channel(p, it->second, *c);
        p->version++;
    }
    return 0;
}

int puddle_ponds_edited(puddle_ponds *p, const char *id, const char *json, size_t len)
{
    Msg m;
    int64_t ch;
    if (!puddle_json_valid_object(json, len) || !parse_message(puddle_span{json, len}, m, &ch))
        return -1;
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    Channel *c = it == p->ponds.end() ? nullptr : find_channel(it->second, ch);
    if (!c)
        return -1;
    const bool quoted = requote(*c, m.id, &m);
    if (replace_message(*c, std::move(m)) || quoted) {
        save_channel(p, it->second, *c);
        p->version++;
    }
    return 0;
}

int puddle_ponds_deleted(puddle_ponds *p, const char *id, int64_t channel, int64_t message)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    Channel *c = it == p->ponds.end() ? nullptr : find_channel(it->second, channel);
    if (!c)
        return -1;
    const bool quoted = requote(*c, message, nullptr);
    if (drop_message(*c, message) || quoted) {
        save_channel(p, it->second, *c);
        p->version++;
    }
    return 0;
}

int puddle_ponds_reacted(puddle_ponds *p, const char *id, const char *json, size_t len)
{
    puddle_span v = {json, len};
    int64_t mid, ch;
    std::string now;
    if (!puddle_json_valid_object(json, len) || !get_int(v, "id", &mid) || !get_int(v, "channel", &ch))
        return -1;
    clean_reactions(v, now);
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    Channel *c = it == p->ponds.end() ? nullptr : find_channel(it->second, ch);
    if (!c)
        return -1;
    if (set_reactions(*c, mid, now)) {
        save_channel(p, it->second, *c);
        p->version++;
    }
    return 0;
}

int puddle_ponds_seen(puddle_ponds *p, const char *id, int64_t channel)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end() || !find_channel(it->second, channel))
        return -1;
    if (it->second.mentioned.erase(channel)) {
        save_pond(p, it->second);
        p->version++;
    }
    return 0;
}

int puddle_ponds_events(puddle_ponds *p, const char *id, const char *json, size_t len)
{
    puddle_span all = {json, len}, arr, item, v;
    if (!puddle_json_valid_object(json, len))
        return -1;
    if (member(all, "reset", &v))
        return v.len == 4 && !memcmp(v.p, "true", 4) ? 1 : -1;
    int64_t cursor;
    if (!member(all, "events", &arr) || !get_int(all, "cursor", &cursor))
        return -1;
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    Pond &pd = it->second;
    std::vector<int64_t> touched;
    bool members_changed = false, pond_changed = false, voice_changed = false, typing_changed = false;
    size_t cur = 0;
    int r;
    while ((r = puddle_json_array_next(arr, &cur, &item)) == 1) {
        std::string kind;
        puddle_span data;
        int64_t eid;
        if (get_text(item, "kind", 32, 0, kind) && kind == "typing") { /* for us now, with no number */
            std::string who;
            int64_t ch;
            if (member(item, "data", &data) && get_int(data, "channel", &ch) && get_text(data, "member", 64, 0, who) &&
                who != pd.me && pd.members.count(who) && find_channel(pd, ch)) {
                pd.typing[ch][who] = puddle_mono_ms() + TYPING_MS;
                typing_changed = true;
            }
            continue;
        }
        if (!get_int(item, "id", &eid) || !get_text(item, "kind", 32, 0, kind) || !member(item, "data", &data))
            continue; /* one we cannot read changes nothing; the cursor still moves past it */
        if (kind == "message") {
            Msg m;
            int64_t ch;
            Channel *c = parse_message(data, m, &ch) ? find_channel(pd, ch) : nullptr;
            /* one that mentions us (protocol 15), from someone else and newer than what is held: counted until the owner sees it */
            const bool fresh = c && (c->recent.empty() || m.id > c->recent.back().id);
            if (c && fresh && m.author != pd.me) {
                auto me = pd.members.find(pd.me);
                if (mentions_me(m.mentions, pd.me, me != pd.members.end() ? me->second.roles : std::vector<int64_t>())) {
                    pd.mentioned[c->id]++;
                    pond_changed = true;
                }
            }
            if (c && pd.typing.count(c->id) && pd.typing[c->id].erase(m.author)) /* what they were writing is here */
                typing_changed = true;
            if (c && c->filled && append(*c, std::move(m)))
                touched.push_back(c->id);
        } else if (kind == "message_edited") { /* the message as it reads now (protocol 14): in place of what is kept of it */
            Msg m;
            int64_t ch;
            Channel *c = parse_message(data, m, &ch) ? find_channel(pd, ch) : nullptr;
            if (c && requote(*c, m.id, &m)) /* and the replies to it quote it so (protocol 15) */
                touched.push_back(c->id);
            if (c && replace_message(*c, std::move(m)))
                touched.push_back(c->id);
        } else if (kind == "message_deleted") { /* {id, channel}: gone, and what is kept of it with it */
            int64_t mid, ch;
            Channel *c = get_int(data, "id", &mid) && get_int(data, "channel", &ch) ? find_channel(pd, ch) : nullptr;
            if (c && requote(*c, mid, nullptr))
                touched.push_back(c->id);
            if (c && drop_message(*c, mid))
                touched.push_back(c->id);
        } else if (kind == "message_reactions") { /* {id, channel, reactions}: as they are now (protocol 15) */
            int64_t mid, ch;
            std::string now;
            clean_reactions(data, now);
            Channel *c = get_int(data, "id", &mid) && get_int(data, "channel", &ch) ? find_channel(pd, ch) : nullptr;
            if (c && set_reactions(*c, mid, now))
                touched.push_back(c->id);
        } else if (kind == "channel") {
            Channel n;
            if (!parse_channel(data, n))
                continue;
            if (Channel *c = find_channel(pd, n.id)) {
                c->name = n.name, c->topic = n.topic, c->position = n.position, c->voice = n.voice;
                c->voice_server = n.voice_server;
                c->restricted = n.restricted, c->roles = n.roles;
            } else if (pd.channels.size() < MAX_CHANNELS) {
                pd.channels.push_back(std::move(n));
            }
            sort_channels(pd.channels);
            pond_changed = true;
        } else if (kind == "channels") { /* every channel we may see now, in order (protocol 9) */
            puddle_span arr, ci;
            std::vector<Channel> now;
            size_t ccur = 0;
            bool ok = member(data, "channels", &arr);
            while (ok && puddle_json_array_next(arr, &ccur, &ci) == 1) {
                Channel c;
                if (parse_channel(ci, c) && now.size() < MAX_CHANNELS)
                    now.push_back(std::move(c));
            }
            if (ok) {
                replace_channels(p, pd, std::move(now), false);
                pond_changed = voice_changed = true;
            }
        } else if (kind == "role") {
            PondRole n;
            if (parse_role(data, n)) {
                auto r = std::find_if(pd.roles.begin(), pd.roles.end(), [&](const PondRole &x) { return x.id == n.id; });
                if (r != pd.roles.end())
                    *r = std::move(n); /* where it is in the order stays */
                else if (pd.roles.size() < MAX_ROLES) /* a new one is at the bottom */
                    pd.roles.push_back(std::move(n));
                pond_changed = true;
            }
        } else if (kind == "page") { /* made or changed (protocol 11): a new one is last */
            PondPage n;
            if (parse_page(data, n)) {
                auto pg = std::find_if(pd.pages.begin(), pd.pages.end(), [&](const PondPage &x) { return x.id == n.id; });
                if (pg != pd.pages.end())
                    *pg = std::move(n);
                else if (pd.pages.size() < MAX_PAGES)
                    pd.pages.push_back(std::move(n));
                pond_changed = true;
            }
        } else if (kind == "pages") { /* every page we see now, in order (protocol 13) */
            parse_pages(data, pd);
            pond_changed = true;
        } else if (kind == "order" || kind == "orders" || kind == "applications") { /* the app looks again */
            pond_changed = true;
        } else if (kind == "page_deleted") {
            int64_t pid;
            if (get_int(data, "id", &pid)) {
                pd.pages.erase(std::remove_if(pd.pages.begin(), pd.pages.end(), [&](const PondPage &x) { return x.id == pid; }), pd.pages.end());
                pond_changed = true;
            }
        } else if (kind == "page_order") { /* {pages: [ids]}, first to last */
            std::vector<int64_t> order;
            puddle_span arr, item;
            size_t cur = 0;
            int64_t n;
            if (member(data, "pages", &arr) && arr.len && *arr.p == '[') {
                while (puddle_json_array_next(arr, &cur, &item) == 1 && order.size() < MAX_PAGES)
                    if (puddle_json_int64(item, &n) == 0)
                        order.push_back(n);
                auto place = [&](const PondPage &pg) {
                    auto i = std::find(order.begin(), order.end(), pg.id);
                    return i == order.end() ? order.size() : (size_t)(i - order.begin());
                };
                std::stable_sort(pd.pages.begin(), pd.pages.end(), [&](const PondPage &a, const PondPage &b) { return place(a) < place(b); });
                pond_changed = true;
            }
        } else if (kind == "role_order") { /* {roles: [ids]}, highest first (protocol 10) */
            std::vector<int64_t> order;
            puddle_span arr, item;
            size_t cur = 0;
            int64_t n;
            if (member(data, "roles", &arr) && arr.len && *arr.p == '[') {
                while (puddle_json_array_next(arr, &cur, &item) == 1 && order.size() < MAX_ROLES)
                    if (puddle_json_int64(item, &n) == 0)
                        order.push_back(n);
                auto rank = [&](const PondRole &r) {
                    auto i = std::find(order.begin(), order.end(), r.id);
                    return i == order.end() ? order.size() : (size_t)(i - order.begin()); /* one it didn't name: last */
                };
                std::stable_sort(pd.roles.begin(), pd.roles.end(), [&](const PondRole &a, const PondRole &b) { return rank(a) < rank(b); });
                pond_changed = true;
            }
        } else if (kind == "role_deleted") { /* gone from every member and channel too */
            int64_t rid;
            if (get_int(data, "id", &rid)) {
                auto drop = [rid](std::vector<int64_t> &v) { v.erase(std::remove(v.begin(), v.end(), rid), v.end()); };
                pd.roles.erase(std::remove_if(pd.roles.begin(), pd.roles.end(), [&](const PondRole &x) { return x.id == rid; }), pd.roles.end());
                for (auto &[mid, m] : pd.members)
                    drop(m.roles);
                for (auto &c : pd.channels)
                    drop(c.roles);
                pond_changed = members_changed = true;
            }
        } else if (kind == "channel_deleted") {
            int64_t cid;
            if (get_int(data, "id", &cid)) {
                forget_channel_file(p, pd, cid);
                pd.channels.erase(std::remove_if(pd.channels.begin(), pd.channels.end(), [&](const Channel &c) { return c.id == cid; }),
                                  pd.channels.end());
                pd.voice.erase(std::remove_if(pd.voice.begin(), pd.voice.end(), [&](const InVoice &v) { return v.channel == cid; }),
                               pd.voice.end());
                pond_changed = true;
            }
        } else if (kind == "member") {
            std::string mid;
            Member m;
            if (parse_member(p, data, mid, m)) {
                pd.members[mid] = m;
                members_changed = true;
            }
        } else if (kind == "member_left") {
            std::string mid;
            if (get_text(data, "id", PUDDLE_USER_ID_LEN, 0, mid) && mid != pd.me) {
                pd.members.erase(mid);
                pd.voice.erase(std::remove_if(pd.voice.begin(), pd.voice.end(), [&](const InVoice &v) { return v.member == mid; }),
                               pd.voice.end());
                members_changed = true;
            }
        } else if (kind == "voice") {
            InVoice iv;
            if (parse_in_voice(data, iv)) {
                set_in_voice(pd, iv);
                voice_changed = true;
            }
        } else if (kind == "voice_left") {
            std::string mid;
            int64_t cid;
            if (get_text(data, "member", PUDDLE_USER_ID_LEN, 0, mid) && get_int(data, "channel", &cid)) {
                std::string by;
                if (mid == pd.me && get_text(data, "by", PUDDLE_USER_ID_LEN, 0, by) && puddle_id_valid(by.c_str())) /* a moderator's doing */
                    pd.voice_kicks++, pd.voice_kicked_by = by;
                pd.voice.erase(std::remove_if(pd.voice.begin(), pd.voice.end(),
                                              [&](const InVoice &v) { return v.member == mid && v.channel == cid; }),
                               pd.voice.end());
                voice_changed = true;
            }
        } else if (kind == "role_offer") { /* only ever sent to us */
            puddle_span wrap = data;
            Pond o;
            std::string text = "{\"offer\":" + std::string(wrap.p, wrap.len) + "}";
            parse_offer(puddle_span{text.data(), text.size()}, o);
            if (o.offer) {
                pd.offer = o.offer, pd.offer_role = o.offer_role;
                pond_changed = true;
            }
        } else if (kind == "pond") {
            get_text(data, "name", NAME_MAX_CHARS, 0, pd.name);
            get_text(data, "description", DESCRIPTION_MAX_CHARS, 1, pd.description);
            parse_addresses(data, pd);
            puddle_span keysv;
            Pond said;
            if (member(data, "keys", &keysv) && read_chain(keysv, pd.id, said))
                take_keys(pd, said);
            parse_files_max(data, pd);
            parse_dms(data, pd);
            parse_role_colors(data, pd);
            parse_everyone(data, pd);
            parse_icon(data, pd);
            pond_changed = true;
        }
    }
    if (r != 0)
        return -1;
    std::sort(touched.begin(), touched.end());
    touched.erase(std::unique(touched.begin(), touched.end()), touched.end());
    for (int64_t cid : touched)
        if (Channel *c = find_channel(pd, cid))
            save_channel(p, pd, *c);
    if (members_changed)
        save_members(p, pd);
    if (cursor > pd.cursor) {
        pd.cursor = cursor;
        pond_changed = true;
    }
    if (pond_changed || members_changed)
        save_pond(p, pd);
    if (pond_changed || members_changed || voice_changed || typing_changed || !touched.empty())
        p->version++;
    return 0;
}

int puddle_ponds_unfilled(puddle_ponds *p, const char *id, int64_t **channels, size_t *n)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    *n = 0;
    *channels = (int64_t *)calloc(it == p->ponds.end() || it->second.channels.empty() ? 1 : it->second.channels.size(), sizeof **channels);
    if (!*channels || it == p->ponds.end())
        return -1;
    for (auto &c : it->second.channels)
        if (!c.filled)
            (*channels)[(*n)++] = c.id;
    return 0;
}

void puddle_ponds_set_status(puddle_ponds *p, const char *id, const char *status)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it != p->ponds.end() && it->second.status != status) {
        it->second.status = status;
        p->version++;
    }
}

int puddle_ponds_doubted(puddle_ponds *p, const char *id)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    return it != p->ponds.end() && (it->second.status == "not_proven" || it->second.status == "locked");
}

int puddle_ponds_locked(puddle_ponds *p, const char *id)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    return it != p->ponds.end() && it->second.status == "locked";
}

/* which of a Pond's keys: the first 32 hex characters of its SHA-256 */
static bool kid_of(const std::string &key, std::string &kid)
{
    unsigned char pub[32];
    char h[65];
    if (puddle_hex_decode(key.c_str(), pub, 32) != 0)
        return false;
    pp_sha256_hex(pub, 32, h);
    kid.assign(h, PP_HISTORY_KID_LEN);
    return true;
}

int puddle_ponds_locked_offer(puddle_ponds *p, const char *id, const char *json, size_t len, puddle_pond_offer *out)
{
    puddle_span all = {json, len}, v;
    std::string kid, key, sig, unlock, cert, pond_key, want;
    unsigned char upub[32], ppub[32], h[32];
    char text[PUDDLE_USER_ID_LEN + 1];
    Pond said;
    if (!json || !puddle_json_valid_object(json, len) || !get_text(all, "kid", 32, 0, kid) || !get_text(all, "key", 64, 0, key) ||
        !get_text(all, "sig", PP_UNLOCK_SIG_LEN, 0, sig) || !get_text(all, "unlock_key", 64, 0, unlock) ||
        !get_text(all, "cert", PP_UNLOCK_SIG_LEN, 0, cert) || !get_text(all, "pond_key", 64, 0, pond_key) || !member(all, "keys", &v) ||
        key.size() != 64 || unlock.size() != 64 || pond_key.size() != 64 || puddle_hex_decode(key.c_str(), out->key, 32) != 0 ||
        puddle_hex_decode(unlock.c_str(), upub, 32) != 0 || puddle_hex_decode(pond_key.c_str(), ppub, 32) != 0 || !kid_of(pond_key, want) ||
        kid != want || pp_unlock_cert_verify(id, ppub, upub, cert.c_str()) != 1 ||
        pp_unlock_offer_verify(upub, id, kid.c_str(), out->key, sig.c_str()) != 1)
        return -1;
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    if (v.len == 2) { /* no chain: its first key, which the id is the hash of, as long as we hold no chain either */
        puddle_sha256(ppub, 32, h);
        puddle_base32_encode(h, 32, text, sizeof text);
        if (it->second.id != text || it->second.key != pond_key || !it->second.keys.empty())
            return -1;
    } else if (!read_chain(v, it->second.id, said) || said.key != pond_key || !keys_follow(it->second, said)) {
        return -1;
    }
    snprintf(out->kid, sizeof out->kid, "%s", kid.c_str());
    return 0;
}

int puddle_ponds_unlock_key(puddle_ponds *p, const char *id, const char *kid, unsigned char out[32])
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    return it != p->ponds.end() && it->second.unlock.size() == 64 && (!kid || it->second.unlock_kid == kid) &&
                   puddle_hex_decode(it->second.unlock.c_str(), out, 32) == 0
               ? 0
               : -1;
}

int puddle_ponds_set_unlock_key(puddle_ponds *p, const char *id, const unsigned char key[32])
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    it->second.unlock.clear();
    it->second.unlock_kid.clear();
    if (key) {
        char hex[65];
        if (!kid_of(it->second.key, it->second.unlock_kid))
            return -1;
        puddle_hex_encode(key, 32, hex);
        it->second.unlock = hex;
    }
    save_pond(p, it->second);
    p->version++;
    return 0;
}

int puddle_ponds_trust(puddle_ponds *p, const char *id, const unsigned char seal_key[32], const char *info, size_t len)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    Pond &pd = it->second, fresh;
    fresh.id = pd.id;
    Member me;
    std::vector<Channel> channels;
    char want[65];
    puddle_hex_encode(seal_key, 32, want);
    if (!parse_info(p, info, len, fresh, channels, fresh.me, me) || fresh.me != pd.me || fresh.key.empty() || fresh.seal_key != want)
        return -1;
    pd.key = fresh.key, pd.seal_key = fresh.seal_key, pd.keys = fresh.keys;
    pd.status = "connecting";
    save_pond(p, pd);
    p->version++;
    puddle_log(PUDDLE_LOG_INFO, "ponds: the owner trusts another key for %s, after checking it", pd.id.c_str());
    return 0;
}

int puddle_ponds_export(puddle_ponds *p, const char *id, char **json)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return 1;
    const Pond &pd = it->second;
    std::string out = build(1024, [&](puddle_jw *w) {
        puddle_jw_object(w);
        puddle_jw_str(w, "address", pd.address.c_str());
        puddle_jw_str(w, "key", pd.key.c_str());
        puddle_jw_str(w, "seal_key", pd.seal_key.c_str());
        if (!pd.unlock.empty()) {
            puddle_jw_str(w, "unlock", pd.unlock.c_str());
            puddle_jw_str(w, "unlock_kid", pd.unlock_kid.c_str());
        }
        puddle_jw_end_object(w);
    });
    *json = out.empty() ? NULL : strdup(out.c_str());
    return *json ? 0 : -1;
}

void puddle_ponds_adopt_unlock(puddle_ponds *p, const char *id, const char *unlock, const char *unlock_kid)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end() || !it->second.unlock.empty() || !unlock[0])
        return;
    it->second.unlock = unlock;
    it->second.unlock_kid = unlock_kid;
    save_pond(p, it->second);
}

int puddle_ponds_remove(puddle_ponds *p, const char *id)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    puddle_blob_remove_all(p->storage, pond_dir(p, id).c_str());
    puddle_own_left(p->storage, "pond", id); /* the owner's other devices leave it too */
    p->ponds.erase(it);
    p->version++;
    return 0;
}

uint64_t puddle_ponds_version(puddle_ponds *p)
{
    std::lock_guard<std::mutex> g(p->mu);
    return p->version;
}

/* ---------------------------------------------------------------- for the owner */

static void write_summary(puddle_jw *w, const Pond &pd)
{
    puddle_jw_str(w, "id", pd.id.c_str());
    puddle_jw_str(w, "name", pd.name.c_str());
    puddle_jw_str(w, "description", pd.description.c_str());
    char link[PUDDLE_ADDR_MAX + 16];
    puddle_jw_str(w, "address", puddle_link_format(pd.address.c_str(), NULL, NULL, link, sizeof link) == 0 ? link : pd.address.c_str());
    puddle_jw_str(w, "status", pd.status.c_str());
    puddle_jw_flag(w, "can_unlock", !pd.unlock.empty()); /* this Puddle keeps a key that unlocks it (pond#60) */
    write_protocol(w, pd);
    write_files_max(w, pd);
    write_dms(w, pd);
    puddle_jw_str(w, "role_colors", pd.role_colors_enforced ? "enforced" : "choice");
    write_everyone(w, pd);
    puddle_jw_key(w, "icon");
    if (pd.icon.empty())
        puddle_jw_null(w);
    else
        puddle_jw_raw(w, pd.icon.c_str(), pd.icon.size());
    puddle_jw_key(w, "banner");
    if (pd.banner.empty())
        puddle_jw_null(w);
    else
        puddle_jw_raw(w, pd.banner.c_str(), pd.banner.size());
    write_pages(w, pd);
    write_voice_servers(w, pd);
    auto me = pd.members.find(pd.me);
    puddle_jw_str(w, "role", me != pd.members.end() ? me->second.role.c_str() : "member");
    write_offer(w, pd);
    write_roles(w, pd);
    puddle_jw_key(w, "channels");
    puddle_jw_array(w);
    for (auto &c : pd.channels) {
        puddle_jw_object(w);
        puddle_jw_num(w, "id", c.id);
        puddle_jw_str(w, "name", c.name.c_str());
        puddle_jw_str(w, "topic", c.topic.c_str());
        if (c.restricted) /* who may see it: operators, administrators and these; absent for everyone */
            write_ids(w, "roles", c.roles);
        if (!c.overrides.empty()) /* what it allows and denies each role (protocol 13) */
            write_overrides(w, c.overrides);
        puddle_jw_num(w, "last", c.recent.empty() ? 0 : c.recent.back().id);
        auto men = pd.mentioned.find(c.id);
        puddle_jw_num(w, "mentions", men == pd.mentioned.end() ? 0 : men->second); /* not yet seen (protocol 15) */
        puddle_jw_str(w, "kind", c.voice ? "voice" : "text");
        if (c.voice)
            puddle_jw_str(w, "voice_server", c.voice_server.c_str());
        if (auto t = pd.typing.find(c.id); t != pd.typing.end()) { /* who is writing there, and for how much longer */
            const int64_t now = puddle_mono_ms();
            puddle_jw_key(w, "typing");
            puddle_jw_array(w);
            for (const auto &[who, until] : t->second)
                if (until > now) {
                    puddle_jw_object(w);
                    puddle_jw_str(w, "member", who.c_str());
                    puddle_jw_num(w, "ms", until - now);
                    puddle_jw_end_object(w);
                }
            puddle_jw_end_array(w);
        }
        if (c.voice) { /* who is in it now */
            puddle_jw_key(w, "voice");
            puddle_jw_array(w);
            for (auto &v : pd.voice)
                if (v.channel == c.id) {
                    puddle_jw_object(w);
                    puddle_jw_str(w, "member", v.member.c_str());
                    puddle_jw_num(w, "slot", v.slot);
                    puddle_jw_flag(w, "muted", v.muted);
                    puddle_jw_flag(w, "deafened", v.deafened);
                    puddle_jw_flag(w, "camera", v.camera);
                    puddle_jw_flag(w, "screen", v.screen);
                    puddle_jw_flag(w, "server_muted", v.server_muted);
                    puddle_jw_flag(w, "speak", v.speak);
                    puddle_jw_flag(w, "video", v.video);
                    puddle_jw_end_object(w);
                }
            puddle_jw_end_array(w);
        }
        puddle_jw_end_object(w);
    }
    puddle_jw_end_array(w);
}

void puddle_ponds_write_list(puddle_ponds *p, puddle_jw *w)
{
    std::lock_guard<std::mutex> g(p->mu);
    std::vector<const Pond *> order;
    for (auto &[id, pd] : p->ponds)
        order.push_back(&pd);
    std::sort(order.begin(), order.end(), [](const Pond *a, const Pond *b) { return a->joined < b->joined; });
    puddle_jw_object(w);
    puddle_jw_num(w, "version", (int64_t)p->version);
    puddle_jw_key(w, "items");
    puddle_jw_array(w);
    for (auto *pd : order) {
        puddle_jw_object(w);
        write_summary(w, *pd);
        puddle_jw_end_object(w);
    }
    puddle_jw_end_array(w);
    puddle_jw_end_object(w);
}

int puddle_ponds_write_one(puddle_ponds *p, const char *id, puddle_jw *w)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return 1;
    const Pond &pd = it->second;
    puddle_jw_object(w);
    write_summary(w, pd);
    puddle_jw_str(w, "me", pd.me.c_str());
    puddle_jw_key(w, "members");
    puddle_jw_array(w);
    for (auto &[mid, m] : pd.members)
        write_member(w, mid, m);
    puddle_jw_end_array(w);
    puddle_jw_end_object(w);
    return 0;
}

int puddle_ponds_channel_kind(puddle_ponds *p, const char *id, int64_t channel)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    Channel *c = it == p->ponds.end() ? nullptr : find_channel(it->second, channel);
    return !c ? -1 : c->voice ? 1 : 0;
}

int puddle_ponds_dms(puddle_ponds *p, const char *id, int64_t *files_max)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end() || it->second.dms < 0)
        return -1;
    if (files_max)
        *files_max = it->second.dm_files_max;
    return it->second.dms;
}

int puddle_ponds_member(puddle_ponds *p, const char *id, const char *member, char **profile, size_t *len, int *dms)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    auto m = it->second.members.find(member);
    if (m == it->second.members.end())
        return 1;
    if (dms)
        *dms = m->second.dms;
    if (profile) {
        *profile = (char *)malloc(m->second.profile.size() + 1);
        if (!*profile)
            return -1;
        memcpy(*profile, m->second.profile.c_str(), m->second.profile.size() + 1);
        if (len)
            *len = m->second.profile.size();
    }
    return 0;
}

int puddle_ponds_name(puddle_ponds *p, const char *id, char *out, size_t cap)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    snprintf(out, cap, "%s", it->second.name.c_str());
    return 0;
}

int puddle_ponds_me(puddle_ponds *p, const char *id, char out[PUDDLE_USER_ID_LEN + 1])
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    snprintf(out, PUDDLE_USER_ID_LEN + 1, "%s", it->second.me.c_str());
    return 0;
}

int puddle_ponds_has_feature(puddle_ponds *p, const char *id, const char *feature)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    return it != p->ponds.end() && std::find(it->second.features.begin(), it->second.features.end(), feature) != it->second.features.end();
}

int64_t puddle_ponds_voice_kicks(puddle_ponds *p, const char *id)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    return it == p->ponds.end() ? 0 : it->second.voice_kicks;
}

int puddle_ponds_voice_member(puddle_ponds *p, const char *id, int64_t channel, int slot, char out[PUDDLE_USER_ID_LEN + 1])
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    for (auto &v : it->second.voice)
        if (v.channel == channel && v.slot == slot) {
            snprintf(out, PUDDLE_USER_ID_LEN + 1, "%s", v.member.c_str());
            return 0;
        }
    return -1;
}

int puddle_ponds_voice_list(puddle_ponds *p, const char *id, int64_t channel, puddle_pond_in_voice **out, size_t *n)
{
    std::lock_guard<std::mutex> g(p->mu);
    *out = nullptr, *n = 0;
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return -1;
    std::vector<puddle_pond_in_voice> list;
    for (auto &v : it->second.voice)
        if (v.channel == channel) {
            puddle_pond_in_voice e{};
            snprintf(e.member, sizeof e.member, "%s", v.member.c_str());
            e.slot = (int)v.slot, e.muted = v.muted, e.deafened = v.deafened, e.camera = v.camera, e.screen = v.screen;
            list.push_back(e);
        }
    *out = (puddle_pond_in_voice *)calloc(list.size() ? list.size() : 1, sizeof **out);
    if (!*out)
        return -1;
    if (!list.empty())
        memcpy(*out, list.data(), list.size() * sizeof **out);
    *n = list.size();
    return 0;
}

int puddle_ponds_in_voice(puddle_ponds *p, const char *id, int64_t channel, const char *member)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return 0;
    const std::string who = member ? std::string(member) : it->second.me;
    for (auto &v : it->second.voice)
        if (v.channel == channel && v.member == who)
            return 1;
    return 0;
}

int puddle_ponds_has_channel(puddle_ponds *p, const char *id, int64_t channel)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    return it != p->ponds.end() && find_channel(it->second, channel) != nullptr;
}

int puddle_ponds_write_messages(puddle_ponds *p, const char *id, int64_t channel, int64_t before, int limit, puddle_jw *w,
                                const puddle_pond_file_writer *files)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    Channel *c = it == p->ponds.end() ? nullptr : find_channel(it->second, channel);
    if (!c)
        return -1;
    if (!c->filled)
        return 1;
    /* the held messages before `before` */
    size_t end = c->recent.size();
    if (before)
        while (end > 0 && c->recent[end - 1].id >= before)
            end--;
    bool reaches_start = c->complete;
    if (end < (size_t)limit && !reaches_start)
        return 1; /* not enough held: the rest is the Pond's to say */
    size_t start = end > (size_t)limit ? end - (size_t)limit : 0;
    puddle_jw_object(w);
    puddle_jw_key(w, "items");
    puddle_jw_array(w);
    for (size_t i = start; i < end; i++)
        write_message(w, c->id, c->recent[i], files);
    puddle_jw_end_array(w);
    puddle_jw_flag(w, "more", start > 0 || !reaches_start);
    puddle_jw_end_object(w);
    return 0;
}

int puddle_ponds_write_page(const char *json, size_t len, int asked, puddle_jw *w, const puddle_pond_file_writer *files)
{
    puddle_span all = {json, len}, arr, item;
    if (!puddle_json_valid_object(json, len) || !member(all, "messages", &arr))
        return -1;
    std::vector<std::pair<int64_t, Msg>> page;
    size_t cur = 0;
    int r;
    while ((r = puddle_json_array_next(arr, &cur, &item)) == 1) {
        Msg m;
        int64_t ch;
        if (!parse_message(item, m, &ch))
            return -1;
        page.push_back({ch, std::move(m)});
    }
    if (r != 0)
        return -1;
    puddle_jw_object(w);
    puddle_jw_key(w, "items");
    puddle_jw_array(w);
    for (auto m = page.rbegin(); m != page.rend(); ++m)
        write_message(w, m->first, m->second, files);
    puddle_jw_end_array(w);
    puddle_jw_flag(w, "more", (int)page.size() >= asked);
    puddle_jw_end_object(w);
    return 0;
}

int puddle_ponds_write_message(const char *json, size_t len, puddle_jw *w, const puddle_pond_file_writer *files)
{
    Msg m;
    int64_t ch;
    if (!puddle_json_valid_object(json, len) || !parse_message(puddle_span{json, len}, m, &ch))
        return -1;
    write_message(w, ch, m, files);
    return 0;
}

/* One message of the log, cleaned: as a message, with `deleted` ({ts, by}), its `versions` ({text, ts, until, files: [ids]},
 * oldest first), and `removed`, the ids of its files an edit dropped. false if it is malformed. */
static bool write_logged(puddle_jw *w, puddle_span v, const puddle_pond_file_writer *files)
{
    Msg m;
    int64_t ch;
    if (!parse_message(v, m, &ch))
        return false;
    puddle_span dv, vers, item;
    int64_t dts = 0;
    std::string by;
    bool deleted = member(v, "deleted", &dv) && get_int(dv, "ts", &dts) && get_text(dv, "by", PUDDLE_USER_ID_LEN, 0, by);
    /* `files` as kept drops what does not look like a file; `removed` is read again from what the Pond said */
    std::map<std::string, int64_t> removed;
    puddle_span fa;
    if (member(v, "files", &fa)) {
        size_t cur = 0;
        while (puddle_json_array_next(fa, &cur, &item) == 1) {
            std::string fid;
            int64_t at = 0;
            if (get_text(item, "id", PUDDLE_POND_FILE_ID_LEN, 0, fid) && get_int(item, "removed", &at) && at > 0)
                removed[fid] = at;
        }
    }
    puddle_jw_object(w);
    puddle_jw_num(w, "id", m.id);
    puddle_jw_num(w, "channel", ch);
    puddle_jw_str(w, "author", m.author.c_str());
    puddle_jw_str(w, "text", m.text.c_str());
    puddle_jw_num(w, "ts", m.ts);
    if (m.edited > 0)
        puddle_jw_num(w, "edited", m.edited);
    if (deleted) {
        puddle_jw_key(w, "deleted");
        puddle_jw_object(w);
        puddle_jw_num(w, "ts", dts);
        puddle_jw_str(w, "by", by.c_str());
        puddle_jw_end_object(w);
    }
    puddle_jw_key(w, "files");
    puddle_jw_array(w);
    puddle_span arr = {m.files.data(), m.files.size()};
    size_t cur = 0;
    while (!m.files.empty() && puddle_json_array_next(arr, &cur, &item) == 1) {
        if (files)
            files->write(files->user, w, ch, m.id, item.p, item.len);
        else
            puddle_jw_raw(w, item.p, item.len);
    }
    puddle_jw_end_array(w);
    std::vector<std::string> dropped;
    for (auto &[fid, at] : removed)
        dropped.push_back(fid);
    write_names(w, "removed", dropped); /* the files an edit dropped */
    puddle_jw_key(w, "versions");
    puddle_jw_array(w);
    if (member(v, "versions", &vers)) {
        size_t vc = 0;
        while (puddle_json_array_next(vers, &vc, &item) == 1) {
            std::string text;
            int64_t ts = 0, until = 0;
            puddle_span ids;
            if (!get_text(item, "text", PUDDLE_POND_TEXT_MAX, 1, text) || !get_int(item, "ts", &ts) || !get_int(item, "until", &until))
                continue;
            puddle_jw_object(w);
            puddle_jw_str(w, "text", text.c_str());
            puddle_jw_num(w, "ts", ts);
            puddle_jw_num(w, "until", until);
            std::vector<std::string> fids;
            if (member(item, "files", &ids)) {
                size_t ic = 0;
                puddle_span one;
                char fid[PUDDLE_POND_FILE_ID_LEN + 1];
                while (puddle_json_array_next(ids, &ic, &one) == 1 && fids.size() < 16)
                    if (puddle_json_string(one, fid, sizeof fid) == 0 && strlen(fid) == PUDDLE_POND_FILE_ID_LEN &&
                        std::all_of(fid, fid + PUDDLE_POND_FILE_ID_LEN, [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); }))
                        fids.push_back(fid);
            }
            write_names(w, "files", fids);
            puddle_jw_end_object(w);
        }
    }
    puddle_jw_end_array(w);
    puddle_jw_end_object(w);
    return true;
}

int puddle_ponds_write_log(const char *json, size_t len, int one, puddle_jw *w, const puddle_pond_file_writer *files)
{
    puddle_span all = {json, len}, arr, item;
    if (!puddle_json_valid_object(json, len))
        return -1;
    if (one) {
        if (!write_logged(w, all, files))
            return -1;
        return 0;
    }
    if (!member(all, "messages", &arr))
        return -1;
    puddle_jw_object(w);
    puddle_jw_key(w, "items");
    puddle_jw_array(w);
    size_t cur = 0;
    int r;
    while ((r = puddle_json_array_next(arr, &cur, &item)) == 1)
        write_logged(w, item, files); /* newest first, as the Pond gives them */
    puddle_jw_end_array(w);
    puddle_jw_end_object(w);
    return r == 0 ? 0 : -1;
}

int64_t puddle_ponds_files_max(puddle_ponds *p, const char *id)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    return it == p->ponds.end() ? -1 : it->second.files_max;
}

int puddle_ponds_files(puddle_ponds *p, const char *id, puddle_pond_file_fn fn, void *user)
{
    struct One {
        int64_t channel, message, size;
        std::string file;
        int kind; /* PUDDLE_POND_PLAIN... */
    };
    std::vector<One> all;
    {
        std::lock_guard<std::mutex> g(p->mu);
        auto it = p->ponds.find(id);
        if (it == p->ponds.end())
            return -1;
        for (auto &c : it->second.channels)
            for (auto &m : c.recent) {
                puddle_span arr = {m.files.data(), m.files.size()}, item;
                size_t cur = 0;
                while (!m.files.empty() && puddle_json_array_next(arr, &cur, &item) == 1) {
                    One o{c.id, m.id, 0, "", PUDDLE_POND_PLAIN};
                    get_int(item, "size", &o.size);
                    get_text(item, "id", PUDDLE_POND_FILE_ID_LEN, 0, o.file);
                    One t{c.id, m.id, 0, "", PUDDLE_POND_THUMB};
                    if (get_text(item, "thumb", PUDDLE_POND_FILE_ID_LEN, 0, t.file) && !t.file.empty() && get_int(item, "thumb_size", &t.size)) {
                        o.kind = PUDDLE_POND_STOOD_IN;
                        all.push_back(std::move(t));
                    }
                    all.push_back(std::move(o));
                }
            }
    }
    std::stable_sort(all.begin(), all.end(), [](const One &a, const One &b) { return a.message > b.message; });
    for (auto &o : all)
        if (fn(user, o.channel, o.message, o.file.c_str(), o.size, o.kind) != 0)
            break;
    return 0;
}

int puddle_ponds_message_file(puddle_ponds *p, const char *id, int64_t channel, int64_t message, const char *file, int64_t *size)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    Channel *c = it == p->ponds.end() ? nullptr : find_channel(it->second, channel);
    if (!c)
        return -1;
    for (auto &m : c->recent)
        if (m.id == message) {
            puddle_span arr = {m.files.data(), m.files.size()}, item;
            size_t cur = 0;
            std::string fid;
            while (!m.files.empty() && puddle_json_array_next(arr, &cur, &item) == 1)
                if (get_text(item, "id", PUDDLE_POND_FILE_ID_LEN, 0, fid) && fid == file)
                    return get_int(item, "size", size) ? 0 : -1;
        }
    return 1;
}

int puddle_ponds_pictures(puddle_ponds *p, const char *id, puddle_pond_picture_fn fn, void *user)
{
    std::vector<std::string> refs; /* each a cleaned {hash, mime, size} */
    {
        std::lock_guard<std::mutex> g(p->mu);
        auto it = p->ponds.find(id);
        if (it == p->ponds.end())
            return -1;
        if (!it->second.icon.empty())
            refs.push_back(it->second.icon);
        if (!it->second.banner.empty())
            refs.push_back(it->second.banner);
        for (auto &[mid, m] : it->second.members) {
            puddle_span prof = {m.profile.data(), m.profile.size()}, v;
            std::string ref;
            for (const char *slot : {"avatar", "banner", "background"})
                if (!m.profile.empty() && member(prof, slot, &v) && clean_picture(v, ref))
                    refs.push_back(ref);
        }
    }
    std::set<std::string> seen;
    for (auto &r : refs) {
        puddle_span v = {r.data(), r.size()};
        std::string hash, mime;
        int64_t size = 0;
        get_text(v, "hash", 64, 0, hash);
        get_text(v, "mime", 16, 0, mime);
        get_int(v, "size", &size);
        if (seen.insert(hash).second && fn(user, hash.c_str(), mime.c_str(), size) != 0)
            break;
    }
    return 0;
}

void puddle_ponds_touch(puddle_ponds *p, const char *id)
{
    std::lock_guard<std::mutex> g(p->mu);
    if (p->ponds.count(id))
        p->version++;
}

int64_t puddle_ponds_offer(puddle_ponds *p, const char *id)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    return it == p->ponds.end() ? 0 : it->second.offer;
}

void puddle_ponds_answered(puddle_ponds *p, const char *id, const char *role)
{
    std::lock_guard<std::mutex> g(p->mu);
    auto it = p->ponds.find(id);
    if (it == p->ponds.end())
        return;
    Pond &pd = it->second;
    pd.offer = 0, pd.offer_role.clear();
    auto me = pd.members.find(pd.me);
    if (role && me != pd.members.end())
        me->second.role = role;
    save_pond(p, pd);
    save_members(p, pd);
    p->version++;
}
