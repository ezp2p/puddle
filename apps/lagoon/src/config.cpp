#include "config.h"

#include "core/link.h"
#include "core/yamltree.h"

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

bool load_config(const std::string &file, Config *c, std::string *err)
{
    std::string path = file, port;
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
