#ifndef PUDDLE_API_H
#define PUDDLE_API_H

/* The owner API (docs/objects.md): one route table per kind of object. Each handler gets an object from the path,
 * asks it to do something, and answers with the object. routes.cpp adds these tables to the Puddle's routes. */

#include "http/router.h"

#ifdef __cplusplus
extern "C" {
#endif

extern const puddle_route puddle_routes[];               /* api/routes.cpp: health, identity */
extern const size_t puddle_routes_count;
/* The key roll waiting for the owner to confirm (api/routes.cpp). */
puddle_roll_slot *puddle_roll_slot_new(void);
void puddle_roll_slot_free(puddle_roll_slot *s); /* abandons anything pending */

extern const puddle_route puddle_user_routes[];          /* api/users.cpp: users, blocks */
extern const size_t puddle_user_routes_count;
extern const puddle_route puddle_stream_api_routes[];    /* api/streams.cpp: streams, policy, invites */
extern const size_t puddle_stream_api_routes_count;
extern const puddle_route puddle_conversation_routes[];  /* api/conversations.cpp: conversations, messages */
extern const size_t puddle_conversation_routes_count;
extern const puddle_route puddle_profile_api_routes[];   /* api/profiles.cpp: profiles, media */
extern const size_t puddle_profile_api_routes_count;
extern const puddle_route puddle_group_api_routes[];     /* api/groups.cpp: groups */
extern const size_t puddle_group_api_routes_count;
extern const puddle_route puddle_file_api_routes[];      /* api/files.cpp: uploads, files */
extern const size_t puddle_file_api_routes_count;
extern const puddle_route puddle_pond_api_routes[];      /* api/ponds.cpp: Ponds, their channels and messages */
extern const size_t puddle_pond_api_routes_count;
extern const puddle_route puddle_pool_api_routes[];      /* api/pools.cpp: Pools, their channels and messages */
extern const size_t puddle_pool_api_routes_count;
extern const puddle_route puddle_lagoon_routes[];        /* api/lagoons.cpp: the owner's Lagoons (seed nodes for Pools) */
extern const size_t puddle_lagoon_routes_count;
extern const puddle_route puddle_call_api_routes[];      /* api/calls.cpp: calls with friends */
extern const size_t puddle_call_api_routes_count;
extern const puddle_route puddle_levee_routes[];         /* api/levee.cpp: joining and leaving a Levee */
extern const size_t puddle_levee_routes_count;
extern const puddle_route puddle_device_routes[];        /* api/devices.cpp: paired phones, and what a phone calls itself */
extern const size_t puddle_device_routes_count;

#ifdef __cplusplus
}
#endif
#endif
