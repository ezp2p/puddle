#ifndef PUDDLE_HISTORY_H
#define PUDDLE_HISTORY_H

/* Keeping history at rest (the Puddle Protocol's Storage at rest, the wiki's protocol/storage): the history key, what it is
 * wrapped in, tags, and encrypted blobs. libpuddle-proto's (third_party/protocol/lib/include/puddle_proto.h, where each
 * call is described), under Puddle's names. */

#include <puddle_proto.h>

#define PUDDLE_HISTORY_KEY_LEN PP_HISTORY_KEY_LEN
#define PUDDLE_HISTORY_KID_LEN PP_HISTORY_KID_LEN
#define PUDDLE_BLOB_MAGIC PP_BLOB_MAGIC
#define PUDDLE_BLOB_SALT_LEN PP_BLOB_SALT_LEN
#define PUDDLE_BLOB_HEADER_LEN PP_BLOB_HEADER_LEN
#define PUDDLE_FRAME_MAX PP_FRAME_MAX
#define PUDDLE_FRAME_OVERHEAD PP_FRAME_OVERHEAD
#define PUDDLE_WRAP_LEN PP_WRAP_LEN
#define PUDDLE_UNLOCK_SALT_LEN PP_UNLOCK_SALT_LEN

#define puddle_history_key_new pp_history_key_new
#define puddle_history_kid pp_history_kid
#define puddle_history_tag pp_history_tag
#define puddle_blob_header pp_blob_header
#define puddle_blob_header_parse pp_blob_header_parse
#define puddle_blob_key pp_blob_key
#define puddle_blob_seal_frame pp_blob_seal_frame
#define puddle_blob_open_frame pp_blob_open_frame
#define puddle_wrap_history_key pp_wrap_history_key
#define puddle_unwrap_history_key pp_unwrap_history_key
#define puddle_seal_history_key pp_seal_history_key
#define puddle_open_history_key pp_open_history_key
#define puddle_passphrase_key pp_passphrase_key
#define puddle_secret_key pp_secret_key

#endif
