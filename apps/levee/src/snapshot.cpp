#include "snapshot.h"

#include <puddle_proto.h>

#include <openssl/err.h>
#include <openssl/hmac.h>
#include <openssl/sha.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

#include <trantor/utils/Logger.h>

#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>

namespace fs = std::filesystem;

namespace levee {

/* ---- tar ---- */

namespace {

/* a number as tar writes it: octal, or (too big for that) GNU's base 256 */
void number(char *at, size_t len, uint64_t v)
{
    if (v < (1ull << (3 * (len - 1)))) {
        snprintf(at, len, "%0*llo", (int)len - 1, (unsigned long long)v);
        return;
    }
    memset(at, 0, len);
    at[0] = (char)0x80;
    for (size_t i = len - 1; i > 0 && v; i--, v >>= 8)
        at[i] = (char)(v & 0xff);
}

bool header(FILE *out, const std::string &name, uint64_t size, char type)
{
    char h[512] = {};
    memcpy(h, name.data(), std::min<size_t>(name.size(), 100));
    number(h + 100, 8, 0600);
    number(h + 108, 8, 0);
    number(h + 116, 8, 0);
    number(h + 124, 12, size);
    number(h + 136, 12, (uint64_t)time(nullptr));
    memset(h + 148, ' ', 8);
    h[156] = type;
    memcpy(h + 257, "ustar  ", 8); /* GNU, for the long names */
    unsigned sum = 0;
    for (unsigned char c : h)
        sum += c;
    snprintf(h + 148, 8, "%06o", sum);
    return fwrite(h, 1, sizeof h, out) == sizeof h;
}

bool pad(FILE *out, uint64_t size)
{
    static const char zero[512] = {};
    const size_t n = (512 - size % 512) % 512;
    return fwrite(zero, 1, n, out) == n;
}

bool add(FILE *out, const std::string &name, const fs::path &from)
{
    FILE *in = fopen(from.c_str(), "rb");
    if (!in)
        return true; /* deleted since it was listed: not part of this snapshot */
    fseeko(in, 0, SEEK_END);
    const uint64_t size = (uint64_t)ftello(in);
    fseeko(in, 0, SEEK_SET);
    bool ok = true;
    if (name.size() > 100) /* GNU: the name as a file of its own first */
        ok = header(out, "././@LongLink", name.size() + 1, 'L') && fwrite(name.c_str(), 1, name.size() + 1, out) == name.size() + 1 &&
             pad(out, name.size() + 1);
    ok = ok && header(out, name, size, '0');
    std::vector<char> buf(1 << 20);
    for (uint64_t left = size; ok && left;) {
        const size_t want = (size_t)std::min<uint64_t>(left, buf.size());
        size_t got = fread(buf.data(), 1, want, in);
        if (got < want) /* cut short as we read: what the header promised, all the same */
            memset(buf.data() + got, 0, want - got);
        ok = fwrite(buf.data(), 1, want, out) == want;
        left -= want;
    }
    fclose(in);
    return ok && pad(out, size);
}

bool left_out(const std::string &rel)
{
    return rel == "state/node-key" || rel == "state/lagoon/code.json" || (rel.size() > 5 && rel.compare(rel.size() - 5, 5, ".part") == 0);
}

} // namespace

bool write_tar(const std::string &data_dir, const std::string &path, std::string &err)
{
    const fs::path root = fs::path(data_dir) / "node";
    FILE *out = fopen(path.c_str(), "wb");
    if (!out) {
        err = "cannot write " + path;
        return false;
    }
    std::error_code ec;
    fs::permissions(path, fs::perms::owner_read | fs::perms::owner_write, ec);
    bool ok = true;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
    for (; ok && !ec && it != end; it.increment(ec)) {
        std::error_code e;
        const std::string rel = fs::relative(it->path(), root, e).generic_string();
        if (!e && it->is_regular_file(e) && !left_out(rel))
            ok = add(out, "node/" + rel, it->path());
    }
    static const char end_of_tar[1024] = {};
    ok = ok && !ec && fwrite(end_of_tar, 1, sizeof end_of_tar, out) == sizeof end_of_tar;
    ok = fclose(out) == 0 && ok;
    if (!ok) {
        err = ec ? "cannot read " + root.string() + ": " + ec.message() : "cannot write " + path + " (is the disk full?)";
        fs::remove(path, ec);
    }
    return ok;
}

/* ---- S3 ---- */

namespace {

std::string hex(const unsigned char *p, size_t n)
{
    std::string out(2 * n + 1, '\0');
    pp_hex_encode(p, (unsigned)n, &out[0]);
    out.resize(2 * n);
    return out;
}

std::string sha(const std::string &data)
{
    char out[65];
    pp_sha256_hex(data.data(), data.size(), out);
    return out;
}

std::string hmac(const std::string &key, const std::string &data)
{
    unsigned char out[32];
    unsigned len = 0;
    HMAC(EVP_sha256(), key.data(), (int)key.size(), (const unsigned char *)data.data(), data.size(), out, &len);
    return std::string((const char *)out, len);
}

std::string uri_encode(const std::string &s, bool slash)
{
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '.' || c == '_' || c == '~' || (c == '/' && slash))
            out += (char)c;
        else {
            char e[4];
            snprintf(e, sizeof e, "%%%02X", c);
            out += e;
        }
    }
    return out;
}

struct Reply {
    int status = 0;
    std::string headers, body; /* headers in lower case */
};

/* One request on a connection of its own, the server's certificate checked against the system's (or `ca_file`). */
bool http(const S3Config &s3, const std::string &request, const std::string &body, Reply &out, std::string &err)
{
    addrinfo hints{}, *list = nullptr;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(s3.host.c_str(), std::to_string(s3.port).c_str(), &hints, &list) != 0) {
        err = "cannot find " + s3.host;
        return false;
    }
    int fd = -1;
    for (addrinfo *a = list; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, a->ai_socktype, a->ai_protocol);
        timeval wait{ 120, 0 };
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof wait);
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &wait, sizeof wait);
        if (fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen) != 0) {
            close(fd);
            fd = -1;
        }
    }
    freeaddrinfo(list);
    if (fd < 0) {
        err = "cannot reach " + s3.host;
        return false;
    }
    SSL_CTX *ctx = nullptr;
    SSL *ssl = nullptr;
    bool ok = true;
    if (s3.tls) {
        ctx = SSL_CTX_new(TLS_client_method());
        ok = ctx && (s3.ca_file.empty() ? SSL_CTX_set_default_verify_paths(ctx)
                                        : SSL_CTX_load_verify_locations(ctx, s3.ca_file.c_str(), nullptr)) == 1;
        if (ok) {
            SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
            ssl = SSL_new(ctx);
            IpNet net;
            const bool numeric = parse_ipnet(s3.host, net);
            ok = ssl && SSL_set_fd(ssl, fd) == 1 &&
                 (numeric ? X509_VERIFY_PARAM_set1_ip_asc(SSL_get0_param(ssl), s3.host.c_str()) == 1
                          : SSL_set1_host(ssl, s3.host.c_str()) == 1 && SSL_set_tlsext_host_name(ssl, s3.host.c_str()) == 1) &&
                 SSL_connect(ssl) == 1;
        }
        if (!ok)
            err = "cannot make a secure connection to " + s3.host + " (is its certificate good?)";
    }
    auto send_all = [&](const std::string &data) {
        for (size_t at = 0; at < data.size();) {
            const size_t n = std::min<size_t>(data.size() - at, 1 << 20);
            const long did = ssl ? SSL_write(ssl, data.data() + at, (int)n) : send(fd, data.data() + at, n, MSG_NOSIGNAL);
            if (did <= 0)
                return false;
            at += (size_t)did;
        }
        return true;
    };
    std::string in;
    if (ok) {
        const bool sent = send_all(request) && send_all(body);
        char buf[16384];
        long n;
        while ((n = ssl ? SSL_read(ssl, buf, sizeof buf) : recv(fd, buf, sizeof buf, 0)) > 0 && in.size() < (1 << 20))
            in.append(buf, (size_t)n);
        const size_t end = in.find("\r\n\r\n");
        ok = end != std::string::npos && sscanf(in.c_str(), "HTTP/%*s %d", &out.status) == 1;
        if (!ok)
            err = sent ? "no answer from " + s3.host : "the connection to " + s3.host + " broke";
        else {
            out.headers = in.substr(0, end + 2);
            std::transform(out.headers.begin(), out.headers.end(), out.headers.begin(), [](unsigned char c) { return tolower(c); });
            out.body = in.substr(end + 4);
            if (out.headers.find("\r\ntransfer-encoding: chunked") != std::string::npos) {
                std::string whole;
                for (size_t at = 0; at < out.body.size();) {
                    const size_t line = out.body.find("\r\n", at);
                    const size_t len = line == std::string::npos ? 0 : strtoul(out.body.c_str() + at, nullptr, 16);
                    if (!len)
                        break;
                    whole += out.body.substr(line + 2, len);
                    at = line + 2 + len + 2;
                }
                out.body = std::move(whole);
            }
        }
    }
    SSL_free(ssl);
    SSL_CTX_free(ctx);
    close(fd);
    ERR_clear_error();
    return ok;
}

std::string between(const std::string &s, const std::string &from, const std::string &to)
{
    const size_t a = s.find(from);
    const size_t b = a == std::string::npos ? a : s.find(to, a + from.size());
    return b == std::string::npos ? "" : s.substr(a + from.size(), b - a - from.size());
}

/* One signed request for the object `key` */
bool s3_call(const S3Config &s3, const std::string &method, const std::string &key, const std::string &query,
             const std::string &body, Reply &out, std::string &err)
{
    const std::string host = s3.path_style ? s3.host : s3.bucket + "." + s3.host;
    const bool usual = s3.port == (s3.tls ? 443u : 80u);
    const std::string host_header = usual ? host : host + ":" + std::to_string(s3.port),
                      path = uri_encode((s3.path_style ? "/" + s3.bucket : std::string()) + "/" + key, true);
    char when[20];
    const time_t now = time(nullptr);
    tm t{};
    gmtime_r(&now, &t);
    strftime(when, sizeof when, "%Y%m%dT%H%M%SZ", &t);
    const std::string hash = sha(body);
    const std::map<std::string, std::string> headers = { { "host", host_header }, { "x-amz-content-sha256", hash }, { "x-amz-date", when } };
    std::string request = method + " " + path + (query.empty() ? "" : "?" + query) + " HTTP/1.1\r\n";
    for (const auto &[name, value] : headers)
        request += name + ": " + value + "\r\n";
    request += "authorization: " + s3_authorization(method, path, query, headers, hash, s3.region, s3.access_key, s3.secret_key) +
               "\r\ncontent-length: " + std::to_string(body.size()) + "\r\nconnection: close\r\n\r\n";
    S3Config to = s3;
    to.host = host;
    if (!http(to, request, body, out, err))
        return false;
    if (out.status / 100 != 2) {
        err = "S3 answered " + std::to_string(out.status) + " " + between(out.body, "<Code>", "</Code>") + " to " + method + " " + key;
        return false;
    }
    return true;
}

/* The file at `path` as the object `key`: in one request if it is small, else in parts. */
bool s3_upload(const S3Config &s3, const std::string &path, const std::string &key, std::string &err)
{
    std::ifstream in(path, std::ios::binary);
    std::error_code ec;
    const uint64_t size = fs::file_size(path, ec);
    if (!in || ec) {
        err = "cannot read " + path;
        return false;
    }
    /* S3 takes 10 000 parts at most, each 5 MiB or more */
    const uint64_t part = std::max<uint64_t>(s3.part_bytes, size / 9000 + 1);
    std::string piece;
    auto read = [&](uint64_t n) {
        piece.resize((size_t)n);
        return (bool)in.read(&piece[0], (std::streamsize)n);
    };
    Reply r;
    if (size <= part)
        return read(size) && s3_call(s3, "PUT", key, "", piece, r, err);
    if (!s3_call(s3, "POST", key, "uploads=", "", r, err))
        return false;
    const std::string id = between(r.body, "<UploadId>", "</UploadId>");
    if (id.empty()) {
        err = "S3 gave no upload id";
        return false;
    }
    const std::string upload = "uploadId=" + uri_encode(id, false);
    std::string done = "<CompleteMultipartUpload>";
    bool ok = true;
    uint64_t at = 0;
    for (int n = 1; ok && at < size; n++) {
        const uint64_t len = std::min(part, size - at);
        ok = read(len) && s3_call(s3, "PUT", key, "partNumber=" + std::to_string(n) + "&" + upload, piece, r, err);
        /* the ETag as the server wrote it, though the headers are compared in lower case: it is hex, or quoted hex */
        std::string tag = between(r.headers, "\r\netag:", "\r\n");
        tag.erase(0, tag.find_first_not_of(' '));
        done += "<Part><PartNumber>" + std::to_string(n) + "</PartNumber><ETag>" + tag + "</ETag></Part>";
        at += len;
    }
    ok = ok && s3_call(s3, "POST", key, upload, done + "</CompleteMultipartUpload>", r, err);
    if (ok && r.body.find("<Error>") != std::string::npos) { /* S3 may say so with a 200 */
        err = "S3 could not put the parts together: " + between(r.body, "<Code>", "</Code>");
        ok = false;
    }
    if (!ok) {
        std::string ignored;
        s3_call(s3, "DELETE", key, upload, "", r, ignored);
    }
    return ok;
}

/* what was done last: "at <ms> ok|failed", "dir <ms>" when the folder last got one, then "s3 <key>" for each snapshot in the bucket, oldest first */
struct Done {
    int64_t at = 0, dir_at = 0;
    bool ok = false;
    std::vector<std::string> keys;
};

Done load(const std::string &data_dir)
{
    Done d;
    std::ifstream in(data_dir + "/snapshots.state");
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream f(line);
        std::string what, value;
        f >> what >> value;
        if (what == "at") {
            d.at = strtoll(value.c_str(), nullptr, 10);
            f >> value;
            d.ok = value == "ok";
        } else if (what == "dir")
            d.dir_at = strtoll(value.c_str(), nullptr, 10);
        else if (what == "s3" && line.size() > 3)
            d.keys.push_back(line.substr(3)); /* the whole rest: a key may have spaces */
    }
    return d;
}

void save(const std::string &data_dir, const Done &d)
{
    const std::string path = data_dir + "/snapshots.state";
    {
        std::ofstream out(path + ".part");
        out << "at " << d.at << " " << (d.ok ? "ok" : "failed") << "\ndir " << d.dir_at << "\n";
        for (const std::string &k : d.keys)
            out << "s3 " << k << "\n";
    }
    std::error_code ec;
    fs::rename(path + ".part", path, ec);
}

/* "levee-20270101-030000.tar" */
bool ours(const std::string &n)
{
    return n.size() == 25 && n.rfind("levee-", 0) == 0 && n.compare(21, 4, ".tar") == 0;
}

} // namespace

std::string s3_authorization(const std::string &method, const std::string &path, const std::string &query,
                             const std::map<std::string, std::string> &headers, const std::string &payload_sha256,
                             const std::string &region, const std::string &access_key, const std::string &secret_key)
{
    std::string canonical = method + "\n" + path + "\n" + query + "\n", names;
    for (const auto &[name, value] : headers) {
        canonical += name + ":" + value + "\n";
        names += (names.empty() ? "" : ";") + name;
    }
    canonical += "\n" + names + "\n" + payload_sha256;
    const std::string when = headers.at("x-amz-date"), day = when.substr(0, 8), scope = day + "/" + region + "/s3/aws4_request";
    const std::string key = hmac(hmac(hmac(hmac("AWS4" + secret_key, day), region), "s3"), "aws4_request");
    const std::string sig = hmac(key, "AWS4-HMAC-SHA256\n" + when + "\n" + scope + "\n" + sha(canonical));
    return "AWS4-HMAC-SHA256 Credential=" + access_key + "/" + scope + ",SignedHeaders=" + names +
           ",Signature=" + hex((const unsigned char *)sig.data(), sig.size());
}

bool take_snapshot(const Config &cfg, int64_t now_ms, std::string &err, bool retry)
{
    const SnapshotConfig &s = cfg.snapshots;
    Done d = load(cfg.data_dir);
    d.at = now_ms;
    d.ok = false;

    char when[20];
    const time_t t = (time_t)(now_ms / 1000);
    tm parts{};
    gmtime_r(&t, &parts);
    strftime(when, sizeof when, "%Y%m%d-%H%M%S", &parts);
    const std::string name = std::string("levee-") + when + ".tar";

    std::error_code ec;
    const bool to_dir = !s.dir.empty() && !(retry && d.dir_at && now_ms - d.dir_at < (int64_t)(s.every_hours * 3600 * 1000));
    const std::string dir = to_dir ? s.dir : cfg.data_dir;
    fs::create_directories(dir, ec);
    /* one the last run was stopped in the middle of */
    if (to_dir)
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            const std::string n = it->path().filename().string();
            std::error_code e;
            if (n.size() > 5 && n.compare(n.size() - 5, 5, ".part") == 0 && ours(n.substr(0, n.size() - 5)))
                fs::remove(it->path(), e);
        }
    const std::string made = dir + "/" + (to_dir ? name : "snapshot.tar"), part = made + ".part";
    bool ok = write_tar(cfg.data_dir, part, err);
    if (ok) {
        fs::rename(part, made, ec);
        ok = !ec;
        if (!ok)
            err = "cannot put the snapshot in place: " + ec.message();
    }
    if (ok && to_dir)
        d.dir_at = now_ms;
    if (ok && to_dir && s.keep) {
        std::vector<std::string> all;
        for (fs::directory_iterator it(s.dir, ec), end; !ec && it != end; it.increment(ec))
            if (ours(it->path().filename().string()))
                all.push_back(it->path().filename().string());
        std::sort(all.rbegin(), all.rend());
        for (size_t i = s.keep; i < all.size(); i++)
            fs::remove(s.dir + "/" + all[i], ec);
    }
    if (ok && !s.s3.bucket.empty()) {
        const std::string key = s.s3.prefix + name;
        ok = s3_upload(s.s3, made, key, err);
        if (ok) {
            if (std::find(d.keys.begin(), d.keys.end(), key) == d.keys.end())
                d.keys.push_back(key);
            while (s.keep && d.keys.size() > s.keep) {
                Reply r;
                std::string why;
                if (!s3_call(s.s3, "DELETE", d.keys.front(), "", "", r, why) && r.status != 404) {
                    LOG_WARN << "cannot delete an old snapshot: " << why;
                    break;
                }
                d.keys.erase(d.keys.begin());
            }
        }
    }
    if (!to_dir)
        fs::remove(made, ec);
    d.ok = ok;
    save(cfg.data_dir, d);
    return ok;
}

void snapshot_tick(const Config &cfg, int64_t now_ms)
{
    if (!cfg.snapshots.on())
        return;
    const Done d = load(cfg.data_dir);
    const int64_t wait = d.ok ? (int64_t)(cfg.snapshots.every_hours * 3600 * 1000) : 3600 * 1000;
    if (d.at && now_ms - d.at < wait)
        return;
    std::string err;
    if (take_snapshot(cfg, now_ms, err, d.at && !d.ok))
        LOG_INFO << "took a snapshot";
    else
        LOG_WARN << "snapshot failed: " << err;
}

} // namespace levee
