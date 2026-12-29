#pragma once

/* The voice forwarder (part 05, "Voice channels"): members drop into a room and talk, and it forwards. Each member's Puddle
 * makes one WebRTC connection to it (the Puddle offers, it answers), sends its owner's voice on an Opus track, camera on an
 * H.264 track (`video`) and a shared screen on another (`screen`), and gets back every other voice in the room over a data
 * channel, `frames` (a 2-byte slot, a 4-byte RTP timestamp, the Opus frame), and the cameras and screens it asked to watch on
 * its video tracks v1 .. v16. It decodes nothing, so frames a member encrypted pass as they are.
 *
 * Only that: no HTTP, no database, no permissions. The program that uses it says who may join which room and what they may
 * send, and is told who is in it. Rooms and members are opaque strings. Who is where lives in memory. */

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace puddle_sfu {

constexpr int TRACKS = 16;                  /* cameras one member can watch at once: v1 .. v16 */
constexpr int SLOTS = 65535;                /* members in one room, at most (a slot is 2 bytes) */
constexpr size_t FRAME_MAX = 1500;          /* an Opus frame */
constexpr size_t VIDEO_MAX = 512 * 1024;    /* an H.264 access unit */

struct Settings {
    unsigned port = 0;       /* the UDP port every connection shares */
    std::string bind;        /* the address to take it on; "" = every one */
    unsigned max_in_room = 0; /* 0 = no limit but the slots */
    int connect_ms = 20000;  /* a connection not up this long after joining is let go */
    int lost_ms = 10000;     /* nor one that dropped and hasn't come back in this long */
};

/* What a member may send in the room they are in */
struct Rights {
    bool speak = true, video = true; /* video: camera and screen */
};

/* One member in one room, as the others are told of them */
struct Presence {
    std::string room, member;
    int slot = 0;
    bool muted = false, deafened = false, camera = false, screen = false;
    bool server_muted = false; /* by a moderator, for everyone */
    Rights rights;
};

/* Called with the forwarder's lock held, so in order: queue what there is to do and return, and never call back into it
 * (`silenced` excepted: it is asked about every frame, and must be quick). Any may be empty. */
struct Host {
    std::function<void(const Presence &)> changed; /* someone came into a room, or changed how they are in it */
    std::function<void(const std::string &room, const std::string &member, const std::string &by)> left; /* by: a moderator, or "" */
    std::function<bool(const std::string &member)> silenced; /* muted by something of the program's own */
    std::function<void(const std::string &line)> log;
    std::function<void()> check; /* about once a second while anyone is in: time to look for who may no longer be */
};

struct Joined {
    int status = 200;          /* 400, 409, 502, 503 when it didn't work */
    const char *error = "";    /* "bad_sdp", "full", "failed", "busy" */
    std::string session, sdp;  /* the answer to the offer */
    unsigned udp = 0;          /* the port the answer's address is at */
    int slot = 0;
};

class Sfu {
public:
    Sfu(Settings settings, Host host);
    ~Sfu();
    Sfu(const Sfu &) = delete;
    Sfu &operator=(const Sfu &) = delete;

    void start(); /* the deadlines and `check` */
    void stop();  /* every connection closed, nothing more called */

    /* Answer `offer`. Takes a while (it waits on libdatachannel), so not from a thread answering requests. `peer_ip` and
     * `udp`: where the request came from and the port the Puddle's calls use, added as a candidate. Joining leaves the room
     * the member was in; joining the same one again replaces the connection, keeping the slot. */
    Joined join(const std::string &room, const std::string &member, const std::string &offer, int udp, const std::string &peer_ip,
                Rights rights = {});
    /* The next four are false if `session` isn't one of `member`'s */
    bool state(const std::string &member, const std::string &session, std::optional<bool> muted, std::optional<bool> deafened,
               std::optional<bool> camera, std::optional<bool> screen);
    /* `tracks`: track number (1 .. TRACKS) to whose camera goes on it (a member), or whose shared screen ("<member>/screen");
     * "" for none */
    bool watch(const std::string &member, const std::string &session, const std::map<int, std::string> &tracks);
    bool leave(const std::string &member, const std::string &session);

    std::string room_of(const std::string &member); /* "" for none */
    /* Moderation, checked by the caller. False if they are in no room. */
    bool mute(const std::string &member, bool muted);
    bool disconnect(const std::string &member, const std::string &by);
    /* What `check` finds: what they may do now, or out. Nothing happens if they are no longer in `room`. */
    void allow(const std::string &member, const std::string &room, Rights rights);
    void remove(const std::string &member, const std::string &room, const std::string &why);

    std::vector<std::pair<std::string, std::string>> present(); /* (member, room), everyone, connected or not */
    std::vector<Presence> who();                                /* those the others have been told of */

    struct Impl;

private:
    std::shared_ptr<Impl> impl_;
};

} // namespace puddle_sfu
