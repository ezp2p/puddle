#include "config.h"

#include "base/address.h"
#include "base/yamltree.h"
#include "pool/event.hpp"

#include <cstdlib>
#include <cstring>

namespace lagoon {

static const char *env(const char *name)
{
    const char *v = getenv(name);
    return v && *v ? v : nullptr;
}

static bool port_of(const std::string &text, uint16_t *out)
{
    char *end = nullptr;
    long v = strtol(text.c_str(), &end, 10);
    if (text.empty() || *end || v < 1 || v > 65535)
        return false;
    *out = (uint16_t)v;
    return true;
}

static bool yes_or_no(const std::string &text, bool *out)
{
    if (text == "true" || text == "yes" || text == "1")
        *out = true;
    else if (text == "false" || text == "no" || text == "0")
        *out = false;
    else
        return text.empty();
    return true;
}

bool load_config(const std::string &file, Config *c, std::string *err)
{
    std::string path = file, port, seed, voice, voice_port;
    if (path.empty() && env("LAGOON_CONFIG"))
        path = env("LAGOON_CONFIG");
    if (!path.empty()) {
        char why[300] = "";
        ynode *root = puddle_yaml_parse_file(path.c_str(), why, sizeof why);
        if (!root) {
            *err = why;
            return false;
        }
        for (size_t i = 0; ynode_kind(root) == Y_MAP && i < ynode_count(root); i++) {
            const std::string key = ynode_key(root, i);
            const char *v = ynode_scalar(ynode_item(root, i));
            if (key == "listen" && v)
                c->listen = v;
            else if (key == "port" && v)
                port = v;
            else if (key == "address" && v)
                c->address = v;
            else if (key == "data_dir" && v)
                c->data_dir = v;
            else if (key == "seed" && v)
                seed = v;
            else if (key == "voice" && v)
                voice = v;
            else if (key == "voice_port" && v)
                voice_port = v;
            else if (key == "location" && v)
                c->location = v;
            else {
                *err = path + ": what is `" + key + "`?";
                puddle_yaml_free(root);
                return false;
            }
        }
        puddle_yaml_free(root);
    }
    if (env("LAGOON_LISTEN"))
        c->listen = env("LAGOON_LISTEN");
    if (env("LAGOON_PORT"))
        port = env("LAGOON_PORT");
    if (env("LAGOON_ADDRESS"))
        c->address = env("LAGOON_ADDRESS");
    if (env("LAGOON_DATA"))
        c->data_dir = env("LAGOON_DATA");
    if (env("LAGOON_SEED"))
        seed = env("LAGOON_SEED");
    if (env("LAGOON_VOICE"))
        voice = env("LAGOON_VOICE");
    if (env("LAGOON_VOICE_PORT"))
        voice_port = env("LAGOON_VOICE_PORT");
    if (env("LAGOON_LOCATION"))
        c->location = env("LAGOON_LOCATION");
    if (!yes_or_no(seed, &c->seed) || !yes_or_no(voice, &c->voice)) {
        *err = "seed and voice are true or false";
        return false;
    }
    if (!c->seed && !c->voice) {
        *err = "seed and voice are both off: there is nothing to do";
        return false;
    }
    if (!voice_port.empty() && !port_of(voice_port, &c->voice_port)) {
        *err = "voice_port: " + voice_port + " is not a port";
        return false;
    }
    if (!c->location.empty() && !puddle::pool::location_ok(c->location)) {
        *err = "location: " + c->location + " is not an ISO 3166 code such as AU or AU-WA";
        return false;
    }
    if (!port.empty() && !port_of(port, &c->port)) {
        *err = "port: " + port + " is not a port";
        return false;
    }
    if (c->data_dir.empty()) {
        if (!env("HOME")) {
            *err = "set data_dir (or LAGOON_DATA)";
            return false;
        }
        c->data_dir = std::string(env("HOME")) + "/.local/share/lagoon";
    }
    if (!c->address.empty()) {
        puddle_address a;
        if (puddle_address_parse(c->address.c_str(), &a) != 0) {
            *err = "address: " + c->address + " is not host or host:port";
            return false;
        }
        /* no port said: ours, which goes without saying when it is 443 */
        if (c->port != PUDDLE_DEFAULT_PORT && (c->address.rfind(':') == std::string::npos || c->address.back() == ']'))
            c->address += ":" + std::to_string(c->port);
    }
    return true;
}

} // namespace lagoon
