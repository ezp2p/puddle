#pragma once

/* The link a Puddle binds a Levee with, as leveed prints it and leveectl gives it: one levee:// link with what the Levee
 * offers. To relay it carries the join token ("?id=..&k=..&token=.."); to seed, carry voice or store, the node's keys
 * ("&node=..&key=..&seal=..") and, while no Puddle owns it, the one-time code ("&code=.."). */

#include "node.h"
#include "store.h"

#include <string>

namespace levee {

/* `join` is a join link just made ("" for none); `home` is the node's folder when the Levee has one. */
std::string bind_link(const Config &cfg, const std::string &join, node::Home *home);

} // namespace levee
