/* Voice channels in Ponds (docs/ponds.md, "Voice channels"; the Pond's docs/voice.md). See federation/calls.h.
 *
 * We offer a WebRTC connection to the Pond, on our calls port: one Opus track for the owner's voice, and a data channel
 * (`frames`) on which the Pond sends everyone else's, each as its sender's slot (2 bytes), its RTP timestamp (4) and the frame.
 * The Pond answers with its own, and its UDP port; we add its address there as a candidate, since it is the one with a public
 * address. Behind a Levee the connection goes through its relay, so the Pond never sees our address, unless the owner chose
 * to go straight to the Pond (docs/levee.md, "Pond voice"). Whose each slot is comes from the Pond's `voice` events, kept by core/ponds. */
#include "federation/calls.h"

#ifdef PUDDLE_HAVE_CALLS

#include "federation/calls_internal.h"
#include "base/log.h"
#include "platform/clock.h"
#include "core/ponds.h"
#include "federation/ponds.h"
#include "pool/peer.hpp"

#include <openssl/rand.h>

#include <algorithm>
#include <map>
#include <stdlib.h>
#include <string.h>

using namespace callsx;
namespace pool = puddle::pool;

static pool::Peer *pools_of(puddle_ctx *ctx)
{
    return (pool::Peer *)ctx->pools;
}

/* Where a room is, to speak to whoever carries it */
struct Where {
    std::string pond, pool, server;
};

static Where where_of(const PondVoice &v)
{
    return { v.pond, v.pool, v.server };
}

/* A request about our session: state, watch or leave, with `fields` ("" or "\"k\":v,..."). The status, 0 if nobody answered. */
static int session_call(puddle_ctx *ctx, const Where &to, const std::string &session, const char *what, const std::string &fields,
                        const char **code)
{
    std::string reply_body;
    if (!to.pool.empty()) {
        std::string body = "{\"session\":" + pool::json_str(session) + (fields.empty() ? "" : "," + fields) + "}";
        int status = pools_of(ctx)->voice_call(to.pool, to.server, what, body, &reply_body);
        if (!status)
            *code = "unreachable";
        return status;
    }
    std::string body = fields.empty() ? "" : "{" + fields + "}";
    int status = 0;
    char *reply = nullptr;
    size_t len = 0;
    if (puddle_pond_voice_call(ctx, to.pond.c_str(), ("/pond/v1/voice/" + session + "/" + what).c_str(), body.data(), body.size(), &status,
                               &reply, &len, code) != 0)
        return 0;
    free(reply);
    return status;
}

bool callsx::in_voice(puddle_calls *cs)
{
    return cs->voice && cs->voice->state != "ended";
}

/* Close `v`'s connection on the worker, and tell the Pond it left (if it ever got a session). Lock held. */
static void retire(puddle_calls *cs, const VoicePtr &v, bool tell)
{
    if (v->state != "ended")
        v->state = "ended";
    v->open = false;
    auto pc = v->pc;
    v->pc.reset();
    Where to = where_of(*v);
    std::string session = v->session;
    puddle_ctx *ctx = cs->ctx;
    cs->tasks.push_back([ctx, pc, to, session, tell] {
        if (pc) {
            pc->resetCallbacks();
            pc->close();
        }
        if (tell && !session.empty()) {
            const char *code;
            session_call(ctx, to, session, "leave", "", &code);
        }
    });
    cs->wake.notify_all();
    cs->version++;
}

/* It ended without the owner leaving: kept, with why, so the window can say so, until the owner leaves or joins again. Lock
 * held. */
static void end_voice(puddle_calls *cs, const VoicePtr &v, const char *reason)
{
    if (v->state == "ended")
        return;
    if (v->pool.empty())
        puddle_log(PUDDLE_LOG_INFO, "voice: out of channel %lld of pond %.12s… (%s)", (long long)v->channel, v->pond.c_str(), reason);
    else
        puddle_log(PUDDLE_LOG_INFO, "voice: out of channel %.12s… of pool %.12s… (%s)", v->pool_channel.c_str(), v->pool.c_str(), reason);
    v->reason = reason;
    retire(cs, v, true);
}

/* A sealed frame in a Pool's room: opened, if it is one to play (federation/voiceguard.h) */
static bool open_frame(puddle_calls *cs, const std::string &pool_id, const std::string &context, char kind, const unsigned char *sealed,
                       size_t len, std::string *plain)
{
    pool::Key key;
    const int64_t now = puddle_mono_ms();
    if (pools_of(cs->ctx)->voice_key(pool_id, &key))
        cs->voice_guard.key(pool_id, key, now);
    return cs->voice_guard.open(pool_id, context, kind, sealed, len, now, plain);
}

/* A frame the Pond forwarded: [slot][ts][opus], to the owner's device as the member's */
static void voice_frame(puddle_calls *cs, const std::weak_ptr<PondVoice> &weak, const rtc::binary &b)
{
    if (b.size() < 7 || b.size() > 6 + PUDDLE_CALL_FRAME_MAX + pool::VOICE_OVERHEAD)
        return;
    int slot = (int)b[0] << 8 | (int)b[1];
    uint32_t ts = (uint32_t)b[2] << 24 | (uint32_t)b[3] << 16 | (uint32_t)b[4] << 8 | (uint32_t)b[5];
    std::string pond, pool_id, channel_id, speaker;
    int64_t channel;
    puddle_call_frame_fn fn;
    void *user;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        VoicePtr v = weak.lock();
        if (!v || v->state == "ended" || v != cs->voice || v->deafened || !cs->on_audio)
            return;
        pond = v->pond, channel = v->channel;
        pool_id = v->pool, channel_id = v->pool_channel;
        fn = cs->on_audio, user = cs->on_audio_user;
        for (const PoolPerson &p : v->here)
            if (p.slot == slot)
                speaker = p.member;
        if (!pool_id.empty() && speaker.empty())
            v->who_at = 0; /* someone new: ask who, now */
    }
    if (!pool_id.empty()) { /* whose it is says which key opens it */
        const unsigned char *sealed = (const unsigned char *)b.data() + 6;
        std::string plain;
        if (speaker.empty() || !open_frame(cs, pool_id, pool::voice_context(pool_id, channel_id, speaker), 'a', sealed, b.size() - 6, &plain))
            return;
        fn(user, "voice", speaker.c_str(), (const unsigned char *)plain.data(), plain.size(), ts);
        return;
    }
    /* whose: as the Pond said in its events; one we haven't heard of yet is its slot, until we have */
    char from[PUDDLE_USER_ID_LEN + 16];
    if (!cs->ctx->ponds || puddle_ponds_voice_member(cs->ctx->ponds, pond.c_str(), channel, slot, from) != 0)
        snprintf(from, sizeof from, "slot:%d", slot);
    fn(user, "voice", from, (const unsigned char *)b.data() + 6, b.size() - 6, ts);
}

/* A camera or screen we watch, on track `n`: to the owner's device, as the member's (or "<id>/screen") */
static void voice_video(puddle_calls *cs, const std::weak_ptr<PondVoice> &weak, int n, const rtc::binary &au, uint32_t ts)
{
    if (au.empty() || au.size() > PUDDLE_CALL_VIDEO_MAX)
        return;
    std::string from, pool_id, channel_id;
    puddle_call_frame_fn fn;
    void *user;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        VoicePtr v = weak.lock();
        if (!v || v->state == "ended" || v != cs->voice || !cs->on_video || v->watching[n].empty())
            return;
        from = v->watching[n];
        pool_id = v->pool, channel_id = v->pool_channel;
        fn = cs->on_video, user = cs->on_video_user;
    }
    if (!pool_id.empty()) {
        const bool screen = from.size() > 7 && from.compare(from.size() - 7, 7, "/screen") == 0;
        std::string sealed, plain;
        if (!pool::voice_video_unwrap((const unsigned char *)au.data(), au.size(), &sealed) ||
            !open_frame(cs, pool_id, pool::voice_context(pool_id, channel_id, screen ? from.substr(0, from.size() - 7) : from),
                        screen ? 's' : 'c', (const unsigned char *)sealed.data(), sealed.size(), &plain))
            return;
        fn(user, "voice", from.c_str(), (const unsigned char *)plain.data(), plain.size(), ts);
        return;
    }
    fn(user, "voice", from.c_str(), (const unsigned char *)au.data(), au.size(), ts);
}

/* The JSON of a request with an SDP in it */
static std::string offer_body(const std::string &sdp, unsigned udp)
{
    std::string buf(sdp.size() * 2 + 128, '\0');
    puddle_jw w;
    puddle_jw_init(&w, buf.data(), buf.size());
    puddle_jw_object(&w);
    puddle_jw_str(&w, "sdp", sdp.c_str());
    puddle_jw_num(&w, "udp", udp);
    puddle_jw_end_object(&w);
    buf.resize(puddle_jw_finish(&w));
    return buf;
}

/* Our side of the connection, and the Pond's answer to it. 0, or -1 with `code`. */
static int connect_voice(puddle_calls *cs, const VoicePtr &v, const char **code)
{
    std::weak_ptr<PondVoice> weak = v;
    std::shared_ptr<rtc::PeerConnection> pc;
    try {
        pc = std::make_shared<rtc::PeerConnection>(pc_config(cs, true));
        pc->onStateChange([cs, weak](rtc::PeerConnection::State s) {
            std::lock_guard<std::mutex> g(cs->mu);
            VoicePtr v = weak.lock();
            if (!v || v->state == "ended")
                return;
            if (s == rtc::PeerConnection::State::Connected) {
                v->lost_since = 0;
                if (v->state != "active")
                    puddle_log(PUDDLE_LOG_INFO, "voice: in %s %.12s…", v->pool.empty() ? "pond" : "a room of pool",
                               v->pool.empty() ? v->pond.c_str() : v->pool.c_str());
                v->state = "active";
            } else if (!v->lost_since) { /* disconnected, failed or closed: it may come back; the worker lets it go if not */
                v->lost_since = now_of(cs);
            }
            cs->version++;
        });
        rtc::Description::Audio audio("audio", rtc::Description::Direction::SendOnly);
        audio.addOpusCodec(111);
        auto track = pc->addTrack(audio);
        opus_handler(track);
        track->onOpen([cs, weak] {
            std::lock_guard<std::mutex> g(cs->mu);
            if (VoicePtr v = weak.lock())
                v->open = true;
        });
        rtc::DataChannelInit init;
        init.reliability.unordered = true;
        init.reliability.maxRetransmits = 0; /* a frame late is a frame lost: the jitter buffer covers it */
        /* our camera and our screen (sent while on), and v1 .. v16, what we watch of everyone else's */
        auto vt = pc->addTrack(video_media(VIDEO_MID, rtc::Description::Direction::SendOnly));
        h264_handler(vt);
        auto st = pc->addTrack(video_media(SCREEN_MID, rtc::Description::Direction::SendOnly));
        h264_handler(st);
        std::shared_ptr<rtc::Track> watch[POND_WATCH + 1];
        for (int n = 1; n <= POND_WATCH; n++) {
            const std::string mid = "v" + std::to_string(n);
            watch[n] = pc->addTrack(video_media(mid.c_str(), rtc::Description::Direction::RecvOnly));
            h264_handler(watch[n]);
            watch[n]->onFrame([cs, weak, n](rtc::binary data, rtc::FrameInfo info) { voice_video(cs, weak, n, data, info.timestamp); });
        }
        auto dc = pc->createDataChannel("frames", init);
        dc->onMessage([cs, weak](rtc::message_variant m) {
            if (auto *b = std::get_if<rtc::binary>(&m))
                voice_frame(cs, weak, *b);
        });
        {
            std::lock_guard<std::mutex> g(cs->mu);
            v->pc = pc, v->track = track, v->dc = dc, v->vtrack = vt, v->strack = st;
            v->vbase = random32(), v->sbase = random32();
            for (int n = 1; n <= POND_WATCH; n++)
                v->watch[n] = watch[n];
        }
        pc->setLocalDescription();
        if (!gathered(pc, cs, [] { return true; }))
            throw std::runtime_error("no description");
    } catch (const std::exception &e) {
        puddle_log(PUDDLE_LOG_WARN, "voice: can't make a connection: %s", e.what());
        return *code = "failed", -1;
    }

    std::string answer;
    int status = 0;
    if (!v->pool.empty()) {
        std::string body = offer_body(std::string(*pc->localDescription()), (unsigned)our_udp(cs));
        body = "{\"channel\":" + pool::json_str(v->pool_channel) + "," + body.substr(1);
        status = pools_of(cs->ctx)->voice_call(v->pool, v->server, "join", body, &answer);
        if (!status)
            return *code = "unreachable", -1;
    } else {
        std::string target = "/pond/v1/channels/" + std::to_string(v->channel) + "/voice/join";
        /* our calls port, for the Pond to add at the address the request came from; 0 behind a Levee, since the request comes
         * from the Levee's address and our candidates (the relay's, or our own if the owner chose so) are in the offer */
        std::string body = offer_body(std::string(*pc->localDescription()), (unsigned)our_udp(cs));
        char *reply = nullptr;
        size_t len = 0;
        if (puddle_pond_voice_call(cs->ctx, v->pond.c_str(), target.c_str(), body.data(), body.size(), &status, &reply, &len, code) != 0)
            return -1;
        answer.assign(reply, len);
        free(reply);
    }
    if (status != 200) {
        std::string e = error_of(answer);
        *code = status == 404 ? "no_channel" : e == "full" ? "full" : e == "no_voice_server" ? "no_voice_server" : "failed";
        return -1;
    }
    puddle_span all = {answer.data(), answer.size()}, f;
    std::string sdp(answer.size() + 1, '\0'), session(64, '\0');
    int64_t udp = 0, slot = 0;
    if (puddle_json_member(all.p, all.len, "sdp", &f) != 0 || puddle_json_string(f, sdp.data(), sdp.size()) != 0 ||
        puddle_json_member(all.p, all.len, "session", &f) != 0 || puddle_json_string(f, session.data(), session.size()) != 0 ||
        puddle_json_member(all.p, all.len, "udp", &f) != 0 || puddle_json_int64(f, &udp) != 0 || udp <= 0 || udp > 65535 ||
        puddle_json_member(all.p, all.len, "slot", &f) != 0 || puddle_json_int64(f, &slot) != 0)
        return *code = "failed", -1;
    sdp.resize(strlen(sdp.c_str()));
    session.resize(strlen(session.c_str()));
    {
        std::lock_guard<std::mutex> g(cs->mu);
        v->session = session, v->slot = (int)slot;
    }
    try {
        pc->setRemoteDescription(rtc::Description(sdp, "answer"));
        /* the Pond's own address, at its voice port: it has a public address, so this is the path (no STUN, no TURN) */
        std::string host;
        puddle_pond_conn conn;
        if (!v->pool.empty()) {
            puddle_address a;
            for (const pool::VoiceServer &s : pools_of(cs->ctx)->voice_servers(v->pool, v->pool_channel))
                if (s.id == v->server && puddle_address_parse(s.address.c_str(), &a) == 0)
                    host = a.host;
        } else if (puddle_ponds_conn(cs->ctx->ponds, v->pond.c_str(), &conn) == 0) {
            host = conn.address.host;
        }
        if (!host.empty())
            pc->addRemoteCandidate(
                rtc::Candidate("a=candidate:9 1 UDP 2122000000 " + host + " " + std::to_string(udp) + " typ host", "audio"));
    } catch (const std::exception &e) {
        puddle_log(PUDDLE_LOG_WARN, "voice: the Pond's answer can't be used: %s", e.what());
        return *code = "failed", -1;
    }
    return 0;
}

/* Take `v` as the room we are in, and connect. */
static int enter(puddle_ctx *ctx, const VoicePtr &v, const char **code)
{
    puddle_calls *cs = ctx->calls;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        if (cs->stopping)
            return *code = "failed", -1;
        if (cs->current || group_busy(cs))
            return *code = "busy", -1;
        if (in_voice(cs) && cs->voice->pond == v->pond && cs->voice->channel == v->channel && cs->voice->pool == v->pool &&
            cs->voice->pool_channel == v->pool_channel && cs->voice->server == v->server)
            return 0; /* there already */
        if (cs->voice) {
            v->muted = cs->voice->muted, v->deafened = cs->voice->deafened; /* moving to another channel keeps them */
            retire(cs, cs->voice, cs->voice->state != "ended");
        }
        cs->voice = v;
        cs->version++;
    }
    if (connect_voice(cs, v, code) == 0) {
        if (v->muted || v->deafened) { /* the Pond starts everyone unmuted, with nothing on; moving keeps mute and deafen */
            const char *ignored;
            puddle_voice_state(ctx, v->muted, v->deafened, -1, -1, &ignored);
        }
        return 0;
    }
    std::lock_guard<std::mutex> g(cs->mu);
    if (cs->voice == v) {
        cs->voice.reset();
        retire(cs, v, true);
    }
    return -1;
}

int puddle_voice_join(puddle_ctx *ctx, const char *pond, int64_t channel, const char **code)
{
    puddle_calls *cs = ctx->calls;
    if (!cs)
        return *code = "no_calls", -1;
    if (!ctx->ponds || !pond || puddle_ponds_conn(ctx->ponds, pond, NULL) != 0)
        return *code = "no_pond", -1;
    int kind = puddle_ponds_channel_kind(ctx->ponds, pond, channel);
    if (kind < 0)
        return *code = "no_channel", -1;
    if (kind == 0 || !puddle_ponds_has_feature(ctx->ponds, pond, "voice"))
        return *code = "not_voice", -1;
    auto v = std::make_shared<PondVoice>();
    v->pond = pond, v->channel = channel, v->state = "connecting";
    v->started = now_of(cs);
    v->kicks = ctx->ponds ? puddle_ponds_voice_kicks(ctx->ponds, pond) : 0;
    v->next_ts = random32();
    return enter(ctx, v, code);
}

/* Who a voice server says is in a room. False if it didn't answer. */
static bool ask_who(puddle_ctx *ctx, const std::string &pool_id, const std::string &server, const std::string &channel,
                    std::vector<PoolPerson> *here, int *status_out = nullptr)
{
    std::string reply, list;
    int status = pools_of(ctx)->voice_call(pool_id, server, "who", "{\"channel\":" + pool::json_str(channel) + "}", &reply);
    if (status_out)
        *status_out = status;
    if (status != 200 || !pool::json_get_raw(reply, "here", &list))
        return false;
    here->clear();
    for (const std::string &item : pool::json_items(list)) {
        PoolPerson p;
        int64_t slot = 0, flag = 0;
        if (!pool::json_get(item, "member", &p.member) || !pp_id_valid(p.member.c_str()) || !pool::json_get_int(item, "slot", &slot))
            continue;
        p.slot = (int)slot;
        p.muted = pool::json_get_int(item, "muted", &flag) && flag;
        p.deafened = pool::json_get_int(item, "deafened", &flag) && flag;
        p.camera = pool::json_get_int(item, "camera", &flag) && flag;
        p.screen = pool::json_get_int(item, "screen", &flag) && flag;
        here->push_back(std::move(p));
    }
    return true;
}

/* The server to meet on: the first in order with anyone in the room, else the first that answers. "" if none does. */
static std::string meeting_place(puddle_ctx *ctx, const std::string &pool_id, const std::string &channel,
                                 std::vector<PoolPerson> *here)
{
    std::string first;
    for (const pool::VoiceServer &s : pools_of(ctx)->voice_servers(pool_id, channel)) {
        std::vector<PoolPerson> there;
        if (!ask_who(ctx, pool_id, s.id, channel, &there))
            continue;
        if (!there.empty()) {
            *here = there;
            return s.id;
        }
        if (first.empty())
            first = s.id;
    }
    return first;
}

static VoicePtr pool_room(puddle_calls *cs, const std::string &pool_id, const std::string &channel, const std::string &server)
{
    auto v = std::make_shared<PondVoice>();
    v->pool = pool_id, v->pool_channel = channel, v->server = server, v->state = "connecting";
    v->started = now_of(cs);
    v->next_ts = random32();
    v->have_key = pools_of(cs->ctx)->voice_key(pool_id, &v->seal_key);
    cs->voice_guard.enter(pool_id, v->have_key ? &v->seal_key : nullptr);
    if (RAND_bytes(v->salt, sizeof v->salt) != 1)
        v->have_key = false; /* nothing is sent */
    return v;
}

int puddle_pool_voice_join(puddle_ctx *ctx, const char *pool_id, const char *channel, const char **code)
{
    puddle_calls *cs = ctx->calls;
    if (!cs)
        return *code = "no_calls", -1;
    bool voice = false;
    if (!pools_of(ctx) || !pools_of(ctx)->with(pool_id, [&](pool::Replica &r) { voice = r.state().voice_channels.count(channel) != 0; }))
        return *code = "no_pool", -1;
    if (!voice)
        return *code = "not_voice", -1;
    if (pools_of(ctx)->voice_servers(pool_id, channel).empty())
        return *code = "no_server", -1;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        if (cs->current || group_busy(cs))
            return *code = "busy", -1;
        if (in_voice(cs) && cs->voice->pool == pool_id && cs->voice->pool_channel == channel)
            return 0;
    }
    std::vector<PoolPerson> here;
    std::string server = meeting_place(ctx, pool_id, channel, &here);
    for (int tries = 0; server.empty() && tries < 3; tries++) { /* one just made: the servers may not have heard of it yet */
        std::this_thread::sleep_for(std::chrono::milliseconds(700));
        server = meeting_place(ctx, pool_id, channel, &here);
    }
    if (server.empty())
        return *code = "unreachable", -1;
    VoicePtr v = pool_room(cs, pool_id, channel, server);
    if (!v->have_key)
        return *code = "failed", -1; /* never in the clear */
    v->here = here;
    return enter(ctx, v, code);
}

void puddle_pool_voice_write(puddle_ctx *ctx, const char *pool_id, puddle_jw *w)
{
    puddle_calls *cs = ctx->calls;
    std::string json = "{}";
    if (cs && pools_of(ctx)) {
        std::lock_guard<std::mutex> g(cs->mu);
        auto &rooms = cs->pool_rooms[pool_id];
        json = rooms.json;
        if (!rooms.busy && !cs->stopping && now_of(cs) - rooms.at >= 4000) {
            rooms.busy = true;
            const std::string id = pool_id;
            cs->gtasks.push_back([cs, ctx, id] {
                std::vector<std::string> channels;
                pools_of(ctx)->with(id, [&](pool::Replica &r) {
                    for (const auto &[channel, choice] : r.state().voice_channels)
                        channels.push_back(channel);
                });
                std::string out;
                for (const std::string &channel : channels) {
                    std::vector<PoolPerson> here;
                    const std::string server = meeting_place(ctx, id, channel, &here);
                    if (here.empty())
                        continue;
                    std::string people;
                    for (const PoolPerson &p : here)
                        people += (people.empty() ? "" : ",") +
                                  ("{\"member\":" + pool::json_str(p.member) + ",\"muted\":" + (p.muted ? "true" : "false") +
                                   ",\"deafened\":" + (p.deafened ? "true" : "false") + ",\"camera\":" + (p.camera ? "true" : "false") +
                                   ",\"screen\":" + (p.screen ? "true" : "false") + "}");
                    out += (out.empty() ? "" : ",") + pool::json_str(channel) + ":{\"server\":" + pool::json_str(server) +
                           ",\"here\":[" + people + "]}";
                }
                std::lock_guard<std::mutex> g(cs->mu);
                auto &rooms = cs->pool_rooms[id];
                rooms.json = "{" + out + "}";
                rooms.at = now_of(cs);
                rooms.busy = false;
                cs->version++;
            });
            cs->gwake.notify_one();
        }
    }
    puddle_jw_raw(w, json.data(), json.size());
}

/* In a Pool's room, from the worker: ask who is there, take up a new Pool key, and go where the others are if they are on a
 * server that comes before ours (two who joined at once, or one of them couldn't reach it then). */
static void pool_tick(puddle_calls *cs, const VoicePtr &v, int64_t now)
{
    std::lock_guard<std::mutex> g(cs->mu);
    if (v->who_busy || now < v->who_at || cs->stopping)
        return;
    v->who_busy = true;
    v->who_at = now + 2000;
    const bool look_about = now >= v->move_at;
    if (look_about)
        v->move_at = now + 10000;
    const std::string pool_id = v->pool, channel = v->pool_channel, server = v->server;
    std::weak_ptr<PondVoice> weak = v;
    puddle_ctx *ctx = cs->ctx;
    cs->gtasks.push_back([cs, ctx, weak, pool_id, channel, server, look_about] {
        std::vector<PoolPerson> here;
        int status = 0;
        const bool heard = ask_who(ctx, pool_id, server, channel, &here, &status);
        pool::Key key;
        const bool keyed = pools_of(ctx)->voice_key(pool_id, &key);
        if (keyed) /* also with nobody talking: the old key's time starts now */
            cs->voice_guard.key(pool_id, key, puddle_mono_ms());
        std::string better;
        bool listed = false;
        for (const pool::VoiceServer &s : pools_of(ctx)->voice_servers(pool_id, channel)) {
            if (s.id == server) {
                listed = true;
                break;
            }
            std::vector<PoolPerson> there;
            if (look_about && better.empty() && ask_who(ctx, pool_id, s.id, channel, &there) && !there.empty())
                better = s.id;
        }
        VoicePtr v;
        {
            std::lock_guard<std::mutex> g(cs->mu);
            v = weak.lock();
            if (!v || v != cs->voice || v->state == "ended")
                return;
            v->who_busy = false;
            if (heard) {
                v->here = here;
                cs->version++;
            }
            if (keyed)
                v->seal_key = key;
            if (status == 404 && listed) { /* out of the Pool, or the channel went */
                end_voice(cs, v, "removed");
                return;
            }
        }
        /* the channel now asks for another server, or ours is no longer listed, or the others are elsewhere */
        std::vector<PoolPerson> there;
        std::string to = better;
        if (to.empty() && !listed)
            to = meeting_place(ctx, pool_id, channel, &there);
        if (to.empty() || to == server)
            return;
        VoicePtr next = pool_room(cs, pool_id, channel, to);
        {
            std::lock_guard<std::mutex> g(cs->mu);
            if (cs->voice != v || v->state == "ended" || !next->have_key)
                return;
            next->here = there;
        }
        const char *code;
        enter(ctx, next, &code);
    });
    cs->gwake.notify_one();
}

int puddle_voice_leave(puddle_ctx *ctx, const char **)
{
    puddle_calls *cs = ctx->calls;
    if (!cs)
        return 0;
    std::lock_guard<std::mutex> g(cs->mu);
    if (VoicePtr v = cs->voice) {
        cs->voice.reset();
        retire(cs, v, v->state != "ended");
    }
    return 0;
}

int puddle_voice_state(puddle_ctx *ctx, int muted, int deafened, int camera, int screen, const char **code)
{
    puddle_calls *cs = ctx->calls;
    if (!cs)
        return *code = "no_voice", -1;
    VoicePtr v;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        v = cs->voice;
        if (!v || v->state == "ended")
            return *code = "no_voice", -1;
        if (muted >= 0)
            v->muted = muted;
        if (deafened >= 0)
            v->deafened = deafened;
        if (camera >= 0)
            v->camera = camera;
        if (screen >= 0)
            v->screen = screen;
        cs->version++;
    }
    /* Two changes close together (camera off, then screen off) are sent one after the other, each saying everything as it
     * is when it goes: sent side by side, the older could reach the Pond last and undo the newer. */
    std::lock_guard<std::mutex> one(v->state_mu);
    Where to;
    std::string session, fields;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        to = where_of(*v), session = v->session;
        fields = std::string("\"muted\":") + (v->muted ? "true" : "false") + ",\"deafened\":" + (v->deafened ? "true" : "false") +
                 ",\"camera\":" + (v->camera ? "true" : "false") + ",\"screen\":" + (v->screen ? "true" : "false");
    }
    if (session.empty())
        return 0; /* still joining: join tells the Pond once it has a session */
    const int status = session_call(ctx, to, session, "state", fields, code);
    if (!status)
        return -1;
    if (status == 404) { /* they don't have us in voice any more */
        std::lock_guard<std::mutex> g(cs->mu);
        if (cs->voice && cs->voice->session == session)
            end_voice(cs, cs->voice, "removed");
        return *code = "no_voice", -1;
    }
    return 0;
}

void puddle_voice_write(puddle_ctx *ctx, puddle_jw *w)
{
    puddle_calls *cs = ctx->calls;
    if (!cs) {
        puddle_jw_null(w);
        return;
    }
    std::lock_guard<std::mutex> g(cs->mu);
    VoicePtr v = cs->voice;
    if (!v) {
        puddle_jw_null(w);
        return;
    }
    puddle_jw_object(w);
    if (v->pool.empty()) {
        puddle_jw_str(w, "pond", v->pond.c_str());
        puddle_jw_num(w, "channel", v->channel);
    } else {
        puddle_jw_str(w, "pool", v->pool.c_str());
        puddle_jw_str(w, "channel", v->pool_channel.c_str());
        puddle_jw_str(w, "server", v->server.c_str());
    }
    puddle_jw_str(w, "state", v->state.c_str());
    if (!v->reason.empty())
        puddle_jw_str(w, "reason", v->reason.c_str());
    puddle_jw_num(w, "slot", v->slot);
    puddle_jw_flag(w, "muted", v->muted);
    puddle_jw_flag(w, "deafened", v->deafened);
    puddle_jw_flag(w, "camera", v->camera);
    puddle_jw_flag(w, "screen", v->screen);
    puddle_jw_end_object(w);
}

/* In a Pool's room, what leaves here is sealed: false if it can't be. `out` stays "" in a Pond's. */
static bool seal(puddle_calls *cs, char kind, const unsigned char *frame, size_t len, std::string *out)
{
    pool::Key key;
    std::string context;
    unsigned char salt[pool::VOICE_SALT_LEN];
    uint32_t n;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        VoicePtr v = cs->voice;
        if (!v)
            return false;
        if (v->pool.empty())
            return true;
        if (!v->have_key)
            return false;
        key = v->seal_key;
        context = pool::voice_context(v->pool, v->pool_channel, cs->me);
        memcpy(salt, v->salt, sizeof salt);
        n = v->sealed++;
    }
    *out = pool::voice_seal(key, context, salt, n, kind, frame, len);
    return !out->empty();
}

int puddle_voice_send_audio(puddle_calls *cs, const unsigned char *frame, size_t len)
{
    if (!cs || !frame || !len || len > PUDDLE_CALL_FRAME_MAX)
        return -1;
    std::shared_ptr<rtc::Track> track;
    uint32_t ts;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        VoicePtr v = cs->voice;
        if (!v || v->state != "active" || v->muted || !v->open || !track_open(v->track))
            return -1;
        track = v->track;
        ts = v->next_ts;
        v->next_ts += 960;
    }
    std::string sealed;
    if (!seal(cs, 'a', frame, len, &sealed))
        return -1;
    if (!sealed.empty())
        frame = (const unsigned char *)sealed.data(), len = sealed.size();
    send_on(track, rtc::binary((const std::byte *)frame, (const std::byte *)frame + len), ts);
    return 0;
}

int puddle_voice_send_video(puddle_calls *cs, const unsigned char *frame, size_t len, int screen)
{
    if (!cs || !frame || !len || len > PUDDLE_CALL_VIDEO_MAX)
        return -1;
    std::shared_ptr<rtc::Track> track;
    uint32_t ts;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        VoicePtr v = cs->voice;
        if (!v || v->state != "active" || !(screen ? v->screen : v->camera) || !track_open(screen ? v->strack : v->vtrack))
            return -1;
        track = screen ? v->strack : v->vtrack;
        ts = (screen ? v->sbase : v->vbase) + video_now();
    }
    std::string sealed;
    const bool key_frame = pool::h264_key_frame(frame, len);
    if (!seal(cs, screen ? 's' : 'c', frame, len, &sealed))
        return -1;
    if (!sealed.empty()) {
        sealed = pool::voice_video_wrap(sealed, key_frame);
        frame = (const unsigned char *)sealed.data(), len = sealed.size();
    }
    try {
        track->sendFrame((const rtc::byte *)frame, len, rtc::FrameInfo(ts));
    } catch (const std::exception &) {
        return -1;
    }
    return 0;
}

/* Everyone's camera and screen in the channel, watched: each keeps the track it was given until it goes (nothing moves), a
 * new one takes the first free track, up to POND_WATCH. The Pond is told what changed; while it is being told, nothing else. */
static void watch_everyone(puddle_calls *cs, const VoicePtr &v)
{
    std::string pond;
    int64_t channel;
    Where to;
    std::vector<std::string> want;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        if (v->state != "active" || v->watch_busy || v->session.empty())
            return;
        pond = v->pond, channel = v->channel;
        to = where_of(*v);
        for (const PoolPerson &p : v->here) {
            if (p.member == cs->me)
                continue;
            if (p.camera)
                want.push_back(p.member);
            if (p.screen)
                want.push_back(p.member + "/screen");
        }
    }
    if (to.pool.empty()) {
    puddle_pond_in_voice *list = nullptr;
    size_t n = 0;
    if (!cs->ctx->ponds || puddle_ponds_voice_list(cs->ctx->ponds, pond.c_str(), channel, &list, &n) != 0)
        return;
    for (size_t i = 0; i < n; i++) {
        if (!strcmp(list[i].member, cs->me))
            continue;
        if (list[i].camera)
            want.push_back(list[i].member);
        if (list[i].screen)
            want.push_back(std::string(list[i].member) + "/screen");
    }
    free(list);
    }
    std::map<int, std::string> change;
    std::string session;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        if (cs->voice != v || v->state != "active" || v->watch_busy)
            return;
        std::string next[POND_WATCH + 1];
        for (int t = 1; t <= POND_WATCH; t++)
            if (std::find(want.begin(), want.end(), v->watching[t]) != want.end())
                next[t] = v->watching[t]; /* still on: stays where it is */
        for (auto &key : want) {
            if (std::find(std::begin(next), std::end(next), key) != std::end(next))
                continue;
            for (int t = 1; t <= POND_WATCH; t++)
                if (next[t].empty()) {
                    next[t] = key;
                    break;
                }
        }
        for (int t = 1; t <= POND_WATCH; t++)
            if (next[t] != v->watching[t])
                change[t] = next[t];
        if (change.empty())
            return;
        v->watch_busy = true;
        session = v->session;
    }
    std::string fields = "\"tracks\":{";
    for (auto &[t, key] : change)
        fields += (fields.back() == '{' ? "" : ",") + std::string("\"v") + std::to_string(t) + "\":" +
                  (key.empty() ? "null" : "\"" + key + "\"");
    fields += "}";
    std::weak_ptr<PondVoice> weak = v;
    puddle_ctx *ctx = cs->ctx;
    std::lock_guard<std::mutex> g(cs->mu);
    cs->tasks.push_back([cs, ctx, weak, to, session, fields, change] {
        const char *code;
        bool ok = session_call(ctx, to, session, "watch", fields, &code) == 204;
        std::lock_guard<std::mutex> g(cs->mu);
        if (VoicePtr v = weak.lock()) {
            if (ok)
                for (auto &[t, key] : change)
                    v->watching[t] = key;
            v->watch_busy = false;
        }
    });
    cs->wake.notify_all();
}

void callsx::voice_tick(puddle_calls *cs, int64_t now)
{
    VoicePtr v;
    {
        std::lock_guard<std::mutex> g(cs->mu);
        v = cs->voice;
        if (!v || v->state == "ended")
            return;
        if (v->state == "connecting" && now - v->started >= cs->connect_ms) {
            end_voice(cs, v, "failed"); /* it never got through */
            return;
        }
        if (v->lost_since && now - v->lost_since >= LOST_MS) {
            end_voice(cs, v, "failed"); /* it dropped, and didn't come back */
            return;
        }
        if (v->pool.empty() && cs->ctx->ponds && puddle_ponds_voice_kicks(cs->ctx->ponds, v->pond.c_str()) > v->kicks) {
            end_voice(cs, v, "disconnected"); /* a moderator took us out: not to come back by itself */
            return;
        }
    }
    if (!v->pool.empty())
        pool_tick(cs, v, now);
    watch_everyone(cs, v);
}

void callsx::voice_stop(puddle_calls *cs)
{
    std::lock_guard<std::mutex> g(cs->mu);
    if (VoicePtr v = cs->voice) {
        cs->voice.reset();
        retire(cs, v, v->state != "ended");
    }
}

#endif
