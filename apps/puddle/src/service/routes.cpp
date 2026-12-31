#include "service/routes.h"

#include "api/api.h"
#include "federation/access.h"
#include "federation/calls.h"
#include "federation/files.h"
#include "federation/groupapi.h"
#include "federation/inbound.h"
#include "federation/keysync.h"
#include "federation/messages.h"
#include "federation/own.h"
#include "federation/own_mirror.h"
#include "federation/pools.h"
#include "federation/profiles_api.h"

#include <stdlib.h>
#include <string.h>

const puddle_route *puddle_all_routes(size_t *count)
{
    static puddle_route all[512];
    static size_t n;
    if (n == 0) {
        static const struct { const puddle_route *routes; const size_t *count; } tables[] = {
            { puddle_routes, &puddle_routes_count },
            { puddle_access_routes, &puddle_access_routes_count },
            { puddle_user_routes, &puddle_user_routes_count },
            { puddle_stream_api_routes, &puddle_stream_api_routes_count },
            { puddle_conversation_routes, &puddle_conversation_routes_count },
            { puddle_group_api_routes, &puddle_group_api_routes_count },
            { puddle_profile_api_routes, &puddle_profile_api_routes_count },
            { puddle_file_api_routes, &puddle_file_api_routes_count },
            { puddle_pond_api_routes, &puddle_pond_api_routes_count },
            { puddle_device_routes, &puddle_device_routes_count },
            { puddle_pool_api_routes, &puddle_pool_api_routes_count },
            { puddle_levee_node_routes, &puddle_levee_node_routes_count },
            { puddle_pool_routes, &puddle_pool_routes_count },
            { puddle_levee_routes, &puddle_levee_routes_count },
            { puddle_inbound_routes, &puddle_inbound_routes_count },
            { puddle_message_routes, &puddle_message_routes_count },
            { puddle_sync_routes, &puddle_sync_routes_count },
            { puddle_own_routes, &puddle_own_routes_count },
            { puddle_own_mirror_routes, &puddle_own_mirror_routes_count },
            { puddle_profile_routes, &puddle_profile_routes_count },
            { puddle_group_routes, &puddle_group_routes_count },
            { puddle_file_routes, &puddle_file_routes_count },
            { puddle_call_routes, &puddle_call_routes_count },
            { puddle_call_api_routes, &puddle_call_api_routes_count },
        };
        for (size_t t = 0; t < sizeof tables / sizeof tables[0]; t++) {
            if (n + *tables[t].count > sizeof all / sizeof all[0])
                abort(); /* a programming mistake: more routes than room for them */
            memcpy(all + n, tables[t].routes, *tables[t].count * sizeof *all);
            n += *tables[t].count;
        }
    }
    *count = n;
    return all;
}
