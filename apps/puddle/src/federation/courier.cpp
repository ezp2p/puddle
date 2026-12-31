#include "federation/courier.h"
#include "federation/pond_dms.h"

#include "federation/calls.h"
#include "federation/files.h"
#include "federation/flow.h"
#include "federation/groupflow.h"
#include "federation/keysync.h"
#include "federation/ponds.h"
#include "federation/profiles_api.h"

/* Keys that rolled reach the Ponds too, which are not peers. */
static int keys_rolled(puddle_ctx *ctx)
{
    int rc = puddle_sync_after_roll(ctx);
    puddle_ponds_keys_rolled(ctx);
    return rc;
}

const puddle_courier puddle_federation_courier = {
    puddle_flow_request,
    puddle_flow_owe,
    puddle_profile_push,
    puddle_profile_changed,
    puddle_media_want,
    keys_rolled,
    puddle_group_create,
    puddle_group_invite,
    puddle_group_accept,
    puddle_group_decline,
    puddle_group_leave,
    puddle_group_rename,
    puddle_group_remove,
    puddle_group_vote,
    puddle_group_send_event,
    puddle_file_fetch,
    puddle_file_request,
    puddle_file_answer,
    puddle_pond_join,
    puddle_pond_send,
    puddle_pond_history,
    puddle_pond_leave,
    puddle_pond_trust,
    puddle_pond_unlock_setup,
    puddle_pond_unlock,
    puddle_pond_fetch,
    puddle_pond_admin,
    puddle_call_start,
    puddle_call_accept,
    puddle_call_decline,
    puddle_call_end,
    puddle_calls_write,
    puddle_call_media,
    puddle_call_start_group,
    puddle_voice_join,
    puddle_voice_leave,
    puddle_voice_state,
    puddle_voice_write,
    puddle_pool_voice_join,
    puddle_pool_voice_write,
    puddle_pdm_send_event,
    puddle_pdm_befriend,
    puddle_pdm_retry,
    puddle_pdm_accept,
    puddle_pond_upload,
    puddle_pond_page_fetch,
};
