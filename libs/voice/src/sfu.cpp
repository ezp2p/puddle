/* The forwarder (puddle_sfu.hpp). Taken from Pond's voice channels. */
#include "puddle_sfu.hpp"

#include <openssl/rand.h>
#include <rtc/rtc.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <set>
#include <stdexcept>
#include <thread>

namespace puddle_sfu {

#define OPUS_PT 111
#define H264_PT 96

namespace {

/* `burst` at once, refilled at one per `every_ms` */
struct Bucket {
    double burst;
    int64_t every_ms;
    double tokens = burst;
    int64_t at = 0;
    bool take(int64_t now)
    {
        if (at && now > at)
            tokens = std::min(burst, tokens + (double)(now - at) / (double)every_ms);
        at = now;
        if (tokens < 1)
            return false;
        tokens -= 1;
        return true;
    }
};

std::string brief(const std::string &member) { return member.substr(0, 12) + "..."; }

uint32_t random32()
{
    unsigned char b[4];
    if (RAND_bytes(b, 4) != 1)
        throw std::runtime_error("no randomness");
    return (uint32_t)b[0] << 24 | (uint32_t)b[1] << 16 | (uint32_t)b[2] << 8 | b[3];
}

std::string new_session()
{
    unsigned char b[16];
    char out[27];
    if (RAND_bytes(b, sizeof b) != 1)
        throw std::runtime_error("no randomness");
    static const char abc[] = "abcdefghijklmnopqrstuvwxyz234567";
    uint32_t bits = 0;
    int have = 0, n = 0;
    for (unsigned char c : b) {
        bits = bits << 8 | c;
        for (have += 8; have >= 5; have -= 5)
            out[n++] = abc[bits >> (have - 5) & 31];
    }
    if (have)
        out[n++] = abc[bits << (5 - have) & 31];
    return std::string(out, (size_t)n);
}

int64_t steady_ms()
{
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

bool track_open(const std::shared_ptr<rtc::Track> &t)
{
    try {
        return t && t->isOpen();
    } catch (const std::exception &) {
        return false;
    }
}

/* Say in the track's description which SSRC we send it from: with many tracks in one connection the Puddle can't otherwise
 * tell them apart (libdatachannel gives a packet it can't place to every track). */
uint32_t own_ssrc(const std::shared_ptr<rtc::Track> &track)
{
    uint32_t ssrc = random32() | 1;
    auto d = track->description();
    d.addSSRC(ssrc, std::string("sfu"));
    track->setDescription(std::move(d));
    return ssrc;
}

/* What the Puddle sends us, which we only receive: Opus as whole frames, H.264 as whole access units with long start
 * codes. No SSRC of ours in their descriptions: we send nothing on them (and an answer would turn them down). */
void opus_in(const std::shared_ptr<rtc::Track> &track)
{
    track->setMediaHandler(std::make_shared<rtc::OpusRtpDepacketizer>());
}

void h264_in(const std::shared_ptr<rtc::Track> &track)
{
    track->setMediaHandler(std::make_shared<rtc::H264RtpDepacketizer>(rtc::NalUnit::Separator::LongStartSequence));
}

/* H.264 out (a camera to a watcher), cut into packets (FU-A) with sender reports */
void h264_out(const std::shared_ptr<rtc::Track> &track)
{
    auto rtp = std::make_shared<rtc::RtpPacketizationConfig>(own_ssrc(track), "sfu", H264_PT, rtc::H264RtpPacketizer::ClockRate);
    auto pack = std::make_shared<rtc::H264RtpPacketizer>(rtc::NalUnit::Separator::StartSequence, rtp, 1200);
    pack->addToChain(std::make_shared<rtc::RtcpSrReporter>(rtp));
    track->setMediaHandler(pack);
}

/* An access unit a decoder can start from: it has an IDR slice, or the SPS that comes before one */
bool key_frame(const rtc::binary &au)
{
    for (size_t i = 0; i + 3 < au.size(); i++)
        if (au[i] == std::byte{0} && au[i + 1] == std::byte{0} && au[i + 2] == std::byte{1}) {
            int type = (int)au[i + 3] & 0x1f;
            if (type == 5 || type == 7)
                return true;
            i += 2;
        }
    return false;
}

int media_lines(const std::string &sdp)
{
    int n = 0;
    for (size_t at = 0; (at = sdp.find("m=", at)) != std::string::npos; at += 2)
        if ((at == 0 || sdp[at - 1] == '\n') && (!sdp.compare(at, 7, "m=audio") || !sdp.compare(at, 7, "m=video")))
            n++;
    return n;
}

/* The video track number in a mid "v1" .. "v16", or 0 */
int track_number(const std::string &mid)
{
    if (mid.size() < 2 || mid.size() > 3 || mid[0] != 'v' || mid[1] == '0')
        return 0;
    int n = 0;
    for (size_t i = 1; i < mid.size(); i++) {
        if (mid[i] < '0' || mid[i] > '9')
            return 0;
        n = n * 10 + (mid[i] - '0');
    }
    return n <= TRACKS ? n : 0;
}

} // namespace

/* One member in one room: their connection to us. */
struct Session {
    std::string id, member, room;
    int slot = 0;
    std::shared_ptr<rtc::PeerConnection> pc;
    std::shared_ptr<rtc::Track> voice, camera_in, screen_in; /* theirs to us: held here, since the connection holds its tracks weakly */
    std::shared_ptr<rtc::DataChannel> dc;   /* the others' voices to them */
    std::shared_ptr<rtc::Track> out[TRACKS + 1]; /* [n]: the camera or screen they watch on v<n> */
    uint32_t base[TRACKS + 1] = {};   /* our timestamps on each are the sender's, moved by this much */
    bool waiting[TRACKS + 1] = {};    /* hold back until a key frame: the start of a picture */
    std::string watching[TRACKS + 1]; /* whose camera (a member), or screen ("<member>/screen") */
    bool dc_open = false, connected = false, announced = false, gone = false;
    bool muted = false, deafened = false, camera = false, screen = false;
    bool server_muted = false; /* by a moderator, for everyone */
    Rights rights;
    int64_t started = 0, lost_since = 0;
    Bucket audio_limit{20, 16};             /* about 60 frames a second */
    Bucket video_limit{30, 33};             /* about 30 a second */
    int64_t video_window = 0, video_bytes = 0; /* and 2 Mbit/s */
    Bucket screen_limit{30, 33};            /* a shared screen: as many frames */
    int64_t screen_window = 0, screen_bytes = 0; /* and 4 Mbit/s, for text to stay sharp */
};
using SessionPtr = std::shared_ptr<Session>;

struct Sfu::Impl : std::enable_shared_from_this<Sfu::Impl> {
    Settings set;
    Host host;
    std::mutex mu;
    std::map<std::string, SessionPtr> sessions;  /* by id */
    std::map<std::string, SessionPtr> of_member; /* the one each member has */
    std::map<std::string, std::vector<SessionPtr>> in_room;
    /* connections to close: closing one can wait on its threads, so never in a callback of its own */
    std::deque<std::shared_ptr<rtc::PeerConnection>> closing;
    std::condition_variable wake;
    bool stopping = false;
    std::thread worker;

    Impl(Settings s, Host h) : set(std::move(s)), host(std::move(h)) {}

    void log(const std::string &line)
    {
        if (host.log)
            host.log(line);
    }

    static Presence presence(const Session &s)
    {
        return Presence{s.room, s.member, s.slot, s.muted, s.deafened, s.camera, s.screen, s.server_muted, s.rights};
    }

    /* lock held */
    void announce(const Session &s)
    {
        if (host.changed)
            host.changed(presence(s));
    }

    /* lock held */
    void index()
    {
        in_room.clear();
        for (auto &[id, s] : sessions)
            in_room[s->room].push_back(s);
    }

    /* lock held. Let `s` go: out of the room, its connection closed; the others told if they had been told it came. */
    void drop(const SessionPtr &s, const std::string &why, const std::string &by = "")
    {
        if (s->gone)
            return;
        s->gone = true;
        sessions.erase(s->id);
        if (auto it = of_member.find(s->member); it != of_member.end() && it->second == s)
            of_member.erase(it);
        index();
        if (s->announced && host.left)
            host.left(s->room, s->member, by);
        log(brief(s->member) + " out of " + s->room + " (" + why + ")");
        close(s);
    }

    /* lock held */
    void close(const SessionPtr &s)
    {
        if (s->pc)
            closing.push_back(s->pc);
        s->pc.reset();
        wake.notify_all();
    }

    /* lock held. The smallest slot free in `room`; 0 if none. */
    int free_slot(const std::string &room)
    {
        std::set<int> held;
        if (auto it = in_room.find(room); it != in_room.end())
            for (auto &s : it->second)
                held.insert(s->slot);
        for (int n = 1; n <= SLOTS; n++)
            if (!held.count(n))
                return n;
        return 0;
    }

    /* lock held: the session `id`, if it is `member`'s */
    SessionPtr mine(const std::string &member, const std::string &id)
    {
        auto it = sessions.find(id);
        return it != sessions.end() && it->second->member == member ? it->second : nullptr;
    }

    void on_voice(const std::weak_ptr<Session> &weak, const rtc::binary &frame, uint32_t ts)
    {
        if (frame.empty() || frame.size() > FRAME_MAX)
            return;
        std::vector<std::shared_ptr<rtc::DataChannel>> to;
        rtc::binary msg;
        {
            std::lock_guard<std::mutex> g(mu);
            SessionPtr s = weak.lock();
            if (!s || s->gone || s->muted || s->server_muted || !s->rights.speak || (host.silenced && host.silenced(s->member)) ||
                !s->audio_limit.take(steady_ms())) /* muted by themselves, by a moderator or an admin, or not let speak here */
                return;
            auto it = in_room.find(s->room);
            if (it == in_room.end())
                return;
            for (auto &r : it->second)
                if (r != s && r->dc_open && r->dc && !r->deafened)
                    to.push_back(r->dc);
            if (to.empty())
                return;
            msg.resize(6 + frame.size());
            msg[0] = (std::byte)(s->slot >> 8), msg[1] = (std::byte)(s->slot & 0xff);
            for (int i = 0; i < 4; i++)
                msg[2 + i] = (std::byte)(ts >> (24 - 8 * i));
            std::copy(frame.begin(), frame.end(), msg.begin() + 6);
        }
        for (auto &dc : to)
            try {
                dc->send(msg);
            } catch (const std::exception &) {
            }
    }

    /* A frame of a member's camera, or of the screen they share (`screen`): to each track watching it, from a key frame on */
    void on_video(const std::weak_ptr<Session> &weak, const rtc::binary &au, uint32_t ts, bool screen)
    {
        if (au.empty() || au.size() > VIDEO_MAX)
            return;
        bool key = key_frame(au);
        std::vector<std::pair<std::shared_ptr<rtc::Track>, uint32_t>> to;
        {
            std::lock_guard<std::mutex> g(mu);
            SessionPtr s = weak.lock();
            if (!s || s->gone || !(screen ? s->screen : s->camera) || !s->rights.video)
                return;
            int64_t now = steady_ms();
            int64_t &window = screen ? s->screen_window : s->video_window, &bytes = screen ? s->screen_bytes : s->video_bytes;
            if (now - window >= 1000)
                window = now, bytes = 0;
            if (!(screen ? s->screen_limit : s->video_limit).take(now) || (bytes += (int64_t)au.size()) > (screen ? 4000000 : 2000000) / 8)
                return;
            const std::string key_of = screen ? s->member + "/screen" : s->member;
            auto it = in_room.find(s->room);
            if (it == in_room.end())
                return;
            for (auto &r : it->second) {
                if (r == s)
                    continue;
                for (int n = 1; n <= TRACKS; n++) {
                    if (r->watching[n] != key_of || !track_open(r->out[n]))
                        continue;
                    if (r->waiting[n] && !key)
                        continue;
                    r->waiting[n] = false;
                    to.emplace_back(r->out[n], r->base[n] + ts);
                }
            }
        }
        for (auto &[track, t] : to)
            try {
                track->sendFrame(au, rtc::FrameInfo(t));
            } catch (const std::exception &) {
            }
    }

    void on_state(const std::weak_ptr<Session> &weak, rtc::PeerConnection::State st)
    {
        std::lock_guard<std::mutex> g(mu);
        SessionPtr s = weak.lock();
        if (!s || s->gone)
            return;
        if (st == rtc::PeerConnection::State::Connected) {
            s->connected = true;
            s->lost_since = 0;
            if (!s->announced) {
                s->announced = true;
                announce(*s);
                log(brief(s->member) + " in " + s->room + " (slot " + std::to_string(s->slot) + ")");
            }
        } else if (st == rtc::PeerConnection::State::Disconnected || st == rtc::PeerConnection::State::Failed ||
                   st == rtc::PeerConnection::State::Closed) {
            /* may come back, or the Puddle may join again with a new connection (restarted, or on another network): until
             * lost_ms has passed, that takes this one's place without anyone being told it left. Leaving is a route. */
            if (!s->lost_since)
                s->lost_since = steady_ms();
        }
    }

    static Joined no(int status, const char *error)
    {
        Joined j;
        j.status = status;
        j.error = error;
        return j;
    }

    /* The connection for a join: answers the Puddle's offer. */
    Joined connect(const std::string &room, const std::string &member, const std::string &offer, int udp, const std::string &peer_ip,
                   Rights rights)
    {
        auto s = std::make_shared<Session>();
        s->id = new_session();
        s->member = member;
        s->room = room;
        s->rights = rights;
        s->started = steady_ms();
        for (auto &b : s->base)
            b = random32();
        {
            std::lock_guard<std::mutex> g(mu);
            if (stopping)
                return no(503, "busy");
            SessionPtr old = of_member.count(member) ? of_member[member] : nullptr;
            if (old && old->room == room) { /* again, in the same room: a new connection, the same place */
                s->slot = old->slot;
                s->muted = old->muted, s->deafened = old->deafened, s->camera = old->camera, s->screen = old->screen;
                s->server_muted = old->server_muted;
            } else {
                size_t in = in_room.count(room) ? in_room[room].size() : 0;
                if (set.max_in_room && in >= set.max_in_room)
                    return no(409, "full");
                s->slot = free_slot(room);
                if (!s->slot)
                    return no(409, "full");
            }
        }

        rtc::Configuration conf; /* no ICE servers: the Puddle reaches us at our own address */
        conf.enableIceUdpMux = true;
        conf.disableAutoNegotiation = true; /* the answer waits until each track says its SSRC */
        conf.portRangeBegin = conf.portRangeEnd = (uint16_t)set.port;
        if (!set.bind.empty())
            conf.bindAddress = set.bind;
        std::shared_ptr<rtc::PeerConnection> pc;
        std::string sdp;
        try {
            pc = std::make_shared<rtc::PeerConnection>(conf);
            s->pc = pc;
            std::weak_ptr<Session> weak = s;
            std::weak_ptr<Impl> self = shared_from_this();
            auto seen = std::make_shared<std::atomic<int>>(0);
            pc->onStateChange([self, weak](rtc::PeerConnection::State st) {
                if (auto me = self.lock())
                    me->on_state(weak, st);
            });
            pc->onTrack([self, weak, seen](std::shared_ptr<rtc::Track> track) {
                struct Count {
                    std::shared_ptr<std::atomic<int>> n;
                    ~Count() { (*n)++; }
                } counted{seen};
                auto me = self.lock();
                if (!me)
                    return;
                const std::string mid = track->mid();
                if (mid == "audio" || mid == "video" || mid == "screen") {
                    std::lock_guard<std::mutex> g(me->mu);
                    if (SessionPtr s = weak.lock())
                        (mid == "audio" ? s->voice : mid == "video" ? s->camera_in : s->screen_in) = track;
                }
                if (mid == "audio") {
                    opus_in(track);
                    track->onFrame([self, weak](rtc::binary data, rtc::FrameInfo info) {
                        if (auto me = self.lock())
                            me->on_voice(weak, data, info.timestamp);
                    });
                } else if (mid == "video" || mid == "screen") {
                    h264_in(track);
                    const bool screen = mid == "screen";
                    track->onFrame([self, weak, screen](rtc::binary data, rtc::FrameInfo info) {
                        if (auto me = self.lock())
                            me->on_video(weak, data, info.timestamp, screen);
                    });
                } else if (int n = track_number(mid)) {
                    h264_out(track);
                    std::lock_guard<std::mutex> g(me->mu);
                    if (SessionPtr s = weak.lock())
                        s->out[n] = track;
                }
                /* anything else stays as it came, and gets nothing */
            });
            pc->onDataChannel([self, weak](std::shared_ptr<rtc::DataChannel> dc) {
                auto me = self.lock();
                if (!me || dc->label() != "frames")
                    return;
                {
                    std::lock_guard<std::mutex> g(me->mu);
                    if (SessionPtr s = weak.lock())
                        s->dc = dc;
                }
                dc->onOpen([self, weak] {
                    auto me = self.lock();
                    if (!me)
                        return;
                    std::lock_guard<std::mutex> g(me->mu);
                    if (SessionPtr s = weak.lock())
                        s->dc_open = true;
                });
                dc->onClosed([self, weak] {
                    auto me = self.lock();
                    if (!me)
                        return;
                    std::lock_guard<std::mutex> g(me->mu);
                    if (SessionPtr s = weak.lock())
                        s->dc_open = false;
                });
            });
            pc->setRemoteDescription(rtc::Description(offer, "offer"));
            /* where the request came from, at the port the Puddle's calls use: behind NAT it won't answer, and the address
             * its first check comes from will (a peer-reflexive candidate) */
            if (udp > 0 && !peer_ip.empty()) {
                try {
                    pc->addRemoteCandidate(rtc::Candidate("a=candidate:9 1 UDP 2122000000 " + peer_ip + " " + std::to_string(udp) + " typ host",
                                                          "audio"));
                } catch (const std::exception &) {
                }
            }
            const int want = media_lines(offer);
            for (int i = 0; i < 500 && seen->load() < want; i++)
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            if (seen->load() >= want) {
                pc->setLocalDescription();
                for (int i = 0; i < 500; i++) {
                    if (pc->gatheringState() == rtc::PeerConnection::GatheringState::Complete && pc->localDescription()) {
                        sdp = std::string(*pc->localDescription());
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
            }
        } catch (const std::exception &e) {
            log("an offer from " + brief(member) + " can't be used: " + e.what());
        }
        std::lock_guard<std::mutex> g(mu);
        if (sdp.empty() || stopping || s->gone) {
            if (pc)
                pc->resetCallbacks();
            s->gone = true;
            close(s);
            return sdp.empty() ? no(400, "bad_sdp") : stopping ? no(503, "busy") : no(502, "failed");
        }
        /* in: this member's earlier connection goes; one in another room leaves it */
        if (auto it = of_member.find(member); it != of_member.end()) {
            SessionPtr old = it->second;
            if (old->room == room && old->announced) {
                s->announced = true; /* the same place: nobody needs telling again */
                old->announced = false;
            }
            drop(old, "joined again");
        }
        /* someone else came in meanwhile and took the slot: the next free one (nobody has been told this one yet) */
        if (auto it = in_room.find(room); it != in_room.end())
            for (auto &o : it->second)
                if (o->slot == s->slot) {
                    s->slot = free_slot(room);
                    break;
                }
        sessions[s->id] = s;
        of_member[member] = s;
        index();
        if (s->connected && !s->announced) { /* it came up before we got here */
            s->announced = true;
            announce(*s);
        }
        Joined j;
        j.session = s->id;
        j.sdp = sdp;
        j.udp = set.port;
        j.slot = s->slot;
        return j;
    }

    void work()
    {
        std::unique_lock<std::mutex> lk(mu);
        int64_t next_check = 0;
        for (;;) {
            while (!closing.empty()) {
                auto pc = std::move(closing.front());
                closing.pop_front();
                lk.unlock();
                try {
                    pc->resetCallbacks();
                    pc->close();
                } catch (const std::exception &) {
                }
                pc.reset();
                lk.lock();
            }
            if (stopping)
                break;
            int64_t now = steady_ms();
            std::vector<SessionPtr> late;
            for (auto &[id, s] : sessions)
                if ((!s->connected && now - s->started >= set.connect_ms) || (s->lost_since && now - s->lost_since >= set.lost_ms))
                    late.push_back(s);
            for (auto &s : late)
                drop(s, s->connected ? "connection lost" : "never connected");
            if (now >= next_check && host.check && !sessions.empty()) {
                next_check = now + 1000;
                host.check();
            }
            wake.wait_for(lk, std::chrono::milliseconds(250));
        }
    }
};

Sfu::Sfu(Settings settings, Host host) : impl_(std::make_shared<Impl>(std::move(settings), std::move(host))) {}

Sfu::~Sfu()
{
    stop();
}

void Sfu::start()
{
    std::lock_guard<std::mutex> g(impl_->mu);
    if (!impl_->worker.joinable() && !impl_->stopping)
        impl_->worker = std::thread([impl = impl_] { impl->work(); });
}

void Sfu::stop()
{
    std::thread worker;
    {
        std::lock_guard<std::mutex> g(impl_->mu);
        if (impl_->stopping)
            return;
        for (auto &[id, s] : impl_->sessions) {
            s->gone = true;
            impl_->close(s);
        }
        impl_->sessions.clear();
        impl_->of_member.clear();
        impl_->in_room.clear();
        impl_->stopping = true;
        impl_->wake.notify_all();
        worker = std::move(impl_->worker);
    }
    if (worker.joinable())
        worker.join();
    /* what the worker hadn't closed yet */
    std::deque<std::shared_ptr<rtc::PeerConnection>> left;
    {
        std::lock_guard<std::mutex> g(impl_->mu);
        left.swap(impl_->closing);
    }
    for (auto &pc : left)
        try {
            pc->resetCallbacks();
            pc->close();
        } catch (const std::exception &) {
        }
}

Joined Sfu::join(const std::string &room, const std::string &member, const std::string &offer, int udp, const std::string &peer_ip,
                 Rights rights)
{
    return impl_->connect(room, member, offer, udp, peer_ip, rights);
}

bool Sfu::state(const std::string &member, const std::string &session, std::optional<bool> muted, std::optional<bool> deafened,
                std::optional<bool> camera, std::optional<bool> screen)
{
    std::lock_guard<std::mutex> g(impl_->mu);
    SessionPtr s = impl_->mine(member, session);
    if (!s)
        return false;
    bool changed = (muted && *muted != s->muted) || (deafened && *deafened != s->deafened) || (camera && *camera != s->camera) ||
                   (screen && *screen != s->screen);
    s->screen = screen.value_or(s->screen);
    s->muted = muted.value_or(s->muted);
    s->deafened = deafened.value_or(s->deafened);
    s->camera = camera.value_or(s->camera);
    if (changed && s->announced)
        impl_->announce(*s);
    return true;
}

bool Sfu::watch(const std::string &member, const std::string &session, const std::map<int, std::string> &tracks)
{
    std::lock_guard<std::mutex> g(impl_->mu);
    SessionPtr s = impl_->mine(member, session);
    if (!s)
        return false;
    for (auto &[n, who] : tracks) {
        if (n < 1 || n > TRACKS || s->watching[n] == who)
            continue;
        s->watching[n] = who;
        s->waiting[n] = true; /* a new picture on this track starts at a key frame */
    }
    return true;
}

bool Sfu::leave(const std::string &member, const std::string &session)
{
    std::lock_guard<std::mutex> g(impl_->mu);
    SessionPtr s = impl_->mine(member, session);
    if (!s)
        return false;
    impl_->drop(s, "left");
    return true;
}

std::string Sfu::room_of(const std::string &member)
{
    std::lock_guard<std::mutex> g(impl_->mu);
    auto it = impl_->of_member.find(member);
    return it == impl_->of_member.end() ? std::string() : it->second->room;
}

bool Sfu::mute(const std::string &member, bool muted)
{
    std::lock_guard<std::mutex> g(impl_->mu);
    auto it = impl_->of_member.find(member);
    if (it == impl_->of_member.end())
        return false;
    SessionPtr s = it->second;
    if (s->server_muted != muted) {
        s->server_muted = muted;
        if (s->announced)
            impl_->announce(*s);
    }
    return true;
}

bool Sfu::disconnect(const std::string &member, const std::string &by)
{
    std::lock_guard<std::mutex> g(impl_->mu);
    auto it = impl_->of_member.find(member);
    if (it == impl_->of_member.end())
        return false;
    SessionPtr s = it->second;
    impl_->drop(s, "disconnected by a moderator", by);
    return true;
}

void Sfu::allow(const std::string &member, const std::string &room, Rights rights)
{
    std::lock_guard<std::mutex> g(impl_->mu);
    auto it = impl_->of_member.find(member);
    if (it == impl_->of_member.end() || it->second->room != room)
        return;
    SessionPtr s = it->second;
    const bool changed = s->rights.speak != rights.speak || s->rights.video != rights.video;
    s->rights = rights;
    if (changed && s->announced)
        impl_->announce(*s);
}

void Sfu::remove(const std::string &member, const std::string &room, const std::string &why)
{
    std::lock_guard<std::mutex> g(impl_->mu);
    auto it = impl_->of_member.find(member);
    if (it == impl_->of_member.end() || it->second->room != room)
        return;
    SessionPtr s = it->second;
    impl_->drop(s, why);
}

std::vector<std::pair<std::string, std::string>> Sfu::present()
{
    std::lock_guard<std::mutex> g(impl_->mu);
    std::vector<std::pair<std::string, std::string>> out;
    for (auto &[id, s] : impl_->sessions)
        out.emplace_back(s->member, s->room);
    return out;
}

std::vector<Presence> Sfu::who()
{
    std::lock_guard<std::mutex> g(impl_->mu);
    std::vector<Presence> out;
    for (auto &[room, list] : impl_->in_room)
        for (auto &s : list)
            if (s->announced)
                out.push_back(Impl::presence(*s));
    return out;
}

} // namespace puddle_sfu
