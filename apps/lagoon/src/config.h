#pragma once

/* What a Lagoon is told: an optional YAML file, then the environment (which wins). Nothing else. */

#include <cstdint>
#include <string>

namespace lagoon {

struct Config {
    std::string listen = "::"; /* the address it listens on ("::" is IPv4 and IPv6 both) */
    uint16_t port = 443;
    std::string address; /* "host[:port]" as others reach it; what its link says. No port means 443 */
    std::string data_dir;
    bool seed = true;        /* keep the Pools' messages and files, and pass them on */
    bool voice = false;      /* carry their voice rooms */
    uint16_t voice_port = 0; /* the UDP port every voice connection shares; 0 = `port`'s number */
    std::string location;    /* where it is, for people choosing a voice server: ISO 3166, "AU" or "AU-WA"; "" not said */
};

/* `file` may be "" (then $LAGOON_CONFIG, or none). False with the reason in `err`. */
bool load_config(const std::string &file, Config *out, std::string *err);

} // namespace lagoon
