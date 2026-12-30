#include "voice.h"

#include "base/log.h"

#ifdef LEVEE_HAVE_VOICE
#include <puddle_sfu.hpp>
#endif

#include <map>

using puddle::pool::Answer;
using puddle::pool::json_get;
using puddle::pool::json_get_int;
using puddle::pool::json_get_raw;
using puddle::pool::json_str;
using puddle::pool::Peer;

namespace levee::node {

#ifndef LEVEE_HAVE_VOICE

struct Voice::Impl {};
Voice::Voice(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
Voice::~Voice() = default;
std::unique_ptr<Voice> Voice::make(const Config &, Peer &) { return nullptr; }
Answer Voice::handle(const std::string &, const std::string &, const std::string &, const std::string &) { return Answer(); }
void Voice::tick() {}

#else

struct Voice::Impl {
    Peer &peer;
    std::unique_ptr<puddle_sfu::Sfu> sfu;
};

/* A room is one channel of one Pool: "<pool>/<channel>" */
static std::string room_of(const std::string &pool, const std::string &channel)
{
    return pool + "/" + channel;
}

Voice::Voice(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Voice::~Voice()
{
    impl_->sfu->stop();
}

std::unique_ptr<Voice> Voice::make(const Config &cfg, Peer &peer)
{
    puddle_sfu::Settings s;
    s.port = cfg.voice_port ? cfg.voice_port : cfg.port;
    if (cfg.listen != "::" && cfg.listen != "0.0.0.0")
        s.bind = cfg.listen;
    puddle_sfu::Host host;
    host.log = [](const std::string &line) { puddle_log(PUDDLE_LOG_INFO, "voice: %s", line.c_str()); };
    auto impl = std::make_unique<Impl>(Impl{ peer, nullptr });
    impl->sfu = std::make_unique<puddle_sfu::Sfu>(std::move(s), std::move(host));
    impl->sfu->start();
    return std::unique_ptr<Voice>(new Voice(std::move(impl)));
}

static Answer ok(std::string body)
{
    Answer a;
    a.status = 200;
    a.body = std::move(body);
    return a;
}

static bool flag(const std::string &body, const char *key, std::optional<bool> *out)
{
    std::string raw;
    if (!json_get_raw(body, key, &raw))
        return true;
    if (raw != "true" && raw != "false")
        return false;
    *out = raw == "true";
    return true;
}

/* {"v1": member or "<member>/screen" or null, ...} */
static std::map<int, std::string> tracks_of(const std::string &body)
{
    std::map<int, std::string> out;
    std::string tracks, who;
    if (!json_get_raw(body, "tracks", &tracks))
        return out;
    for (int n = 1; n <= puddle_sfu::TRACKS; n++) {
        const std::string key = "v" + std::to_string(n);
        std::string raw;
        if (!json_get_raw(tracks, key.c_str(), &raw))
            continue;
        who.clear();
        if (raw != "null" && !json_get(tracks, key.c_str(), &who))
            continue;
        out[n] = who;
    }
    return out;
}

Answer Voice::handle(const std::string &pool, const std::string &member, const std::string &what, const std::string &body)
{
    Answer no;
    puddle_sfu::Sfu &sfu = *impl_->sfu;
    std::string channel, session, sdp;
    if (what == "who" || what == "join") {
        if (!json_get(body, "channel", &channel) || !impl_->peer.voice_admits(pool, channel, member))
            return no;
        const std::string room = room_of(pool, channel);
        if (what == "who") {
            std::string here;
            for (const puddle_sfu::Presence &p : sfu.who())
                if (p.room == room)
                    here += (here.empty() ? "" : ",") +
                            ("{\"member\":" + json_str(p.member) + ",\"slot\":" + std::to_string(p.slot) +
                             ",\"muted\":" + (p.muted ? "1" : "0") + ",\"deafened\":" + (p.deafened ? "1" : "0") +
                             ",\"camera\":" + (p.camera ? "1" : "0") + ",\"screen\":" + (p.screen ? "1" : "0") + "}");
            return ok("{\"here\":[" + here + "]}");
        }
        int64_t udp = 0;
        if (!json_get(body, "sdp", &sdp) || !json_get_int(body, "udp", &udp) || udp < 0 || udp > 65535) {
            no.status = 400;
            return no;
        }
        /* we don't add an address of theirs: we are the one with a public address, and learn theirs from their first check */
        puddle_sfu::Joined j = sfu.join(room, member, sdp, 0, "");
        if (j.status != 200) {
            no.status = j.status;
            no.body = std::string("{\"error\":\"") + j.error + "\"}";
            return no;
        }
        return ok("{\"session\":" + json_str(j.session) + ",\"sdp\":" + json_str(j.sdp) + ",\"udp\":" + std::to_string(j.udp) +
                  ",\"slot\":" + std::to_string(j.slot) + "}");
    }
    if (!json_get(body, "session", &session) || sfu.room_of(member).compare(0, pool.size() + 1, pool + "/") != 0)
        return no;
    bool done = false;
    if (what == "state") {
        std::optional<bool> muted, deafened, camera, screen;
        if (!flag(body, "muted", &muted) || !flag(body, "deafened", &deafened) || !flag(body, "camera", &camera) ||
            !flag(body, "screen", &screen)) {
            no.status = 400;
            return no;
        }
        done = sfu.state(member, session, muted, deafened, camera, screen);
    } else if (what == "watch") {
        done = sfu.watch(member, session, tracks_of(body));
    } else if (what == "leave") {
        done = sfu.leave(member, session);
    }
    if (!done)
        return no;
    Answer a = ok("");
    a.status = 204;
    return a;
}

/* The Pool's admin log says who may be where, and it changes without telling us: a member removed or banned, a channel
 * deleted or moved to another server, this server unlisted. */
void Voice::tick()
{
    for (const auto &[member, room] : impl_->sfu->present()) {
        const size_t cut = room.find('/');
        if (!impl_->peer.voice_admits(room.substr(0, cut), room.substr(cut + 1), member))
            impl_->sfu->remove(member, room, "may no longer be there");
    }
}

#endif

} // namespace levee::node
