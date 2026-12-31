#include "bind.h"

namespace levee {

std::string bind_link(const Config &cfg, const std::string &join, node::Home *home)
{
    if (!home)
        return join;
    const std::string code = node::owner(home->st).id.empty() ? node::open_code(home->st) : std::string();
    const std::string mine = node::node_link(home->key, address_with_port(cfg.address), code);
    return join.empty() ? mine : join + "&" + mine.substr(mine.find('?') + 1);
}

} // namespace levee
