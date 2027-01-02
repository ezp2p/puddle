#pragma once

/* Snapshots of what a Levee keeps (`snapshots` in levee.yaml): every so often the node's folder (backups, the copy of the
 * history, Pools) is written to one tar file, into a folder of the operator's choosing, an S3 bucket, or both. All of it
 * is as encrypted as it is on disk. The node's own key and waiting link code are left out, as is everything of the relay. */

#include "config.h"

#include <cstdint>
#include <map>
#include <string>

namespace levee {

/* AWS Signature Version 4 for S3: the Authorization header's value. `path` and `query` are as sent (URI-encoded, the query
 * sorted), `headers` what is signed, names in lower case, with "host" and "x-amz-date" among them. */
std::string s3_authorization(const std::string &method, const std::string &path, const std::string &query,
                             const std::map<std::string, std::string> &headers, const std::string &payload_sha256,
                             const std::string &region, const std::string &access_key, const std::string &secret_key);

/* Write `data_dir`'s node folder to the tar file `path`. false with `err`. */
bool write_tar(const std::string &data_dir, const std::string &path, std::string &err);

/* Take a snapshot now, send it where `cfg` says, and drop the ones past `keep`. false with `err` if any place failed.
 * `retry`: after a failure, when the folder's is not written again if it got its own lately (so an S3 outage doesn't
 * push the folder's older snapshots out). */
bool take_snapshot(const Config &cfg, int64_t now_ms, std::string &err, bool retry = false);

/* Take one if the last was `every_hours` or more ago (after a failure, an hour ago). Called every so often, on a thread
 * that may wait. */
void snapshot_tick(const Config &cfg, int64_t now_ms);

} // namespace levee
