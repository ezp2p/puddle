/* Snapshots: the tar a system `tar` reads back, without the node's key; to a folder, keeping the newest; and to S3, signed
 * as AWS documents it, in one request or in parts, against a stand-in that checks what it is sent. */

#include "config.h"
#include "harness.h"
#include "snapshot.h"

#include <fstream>
#include <mutex>

namespace fs = std::filesystem;
using levee::Config;

static void write(const std::string &path, const std::string &data)
{
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << data;
}

static std::string read(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
}

/* S3 as far as an upload goes: plain HTTP, each signature worked out again from what arrived */
struct S3 {
    unsigned port = 0;
    int fd = -1;
    std::thread th;
    std::mutex mu;
    std::map<std::string, std::string> objects;
    std::map<int, std::string> parts;
    std::vector<std::string> asked;

    void start()
    {
        fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        CHECK(bind(fd, (sockaddr *)&a, sizeof a) == 0 && listen(fd, 8) == 0);
        socklen_t l = sizeof a;
        getsockname(fd, (sockaddr *)&a, &l);
        port = ntohs(a.sin_port);
        th = std::thread([this] {
            for (int c; (c = accept(fd, nullptr, nullptr)) >= 0; close(c))
                serve(c);
        });
    }
    void stop()
    {
        shutdown(fd, SHUT_RDWR);
        th.join();
        close(fd);
    }
    void serve(int c)
    {
        std::string in;
        char buf[65536];
        size_t end = std::string::npos, length = 0;
        while (end == std::string::npos || in.size() < end + 4 + length) {
            const long n = recv(c, buf, sizeof buf, 0);
            if (n <= 0)
                return;
            in.append(buf, (size_t)n);
            if (end == std::string::npos && (end = in.find("\r\n\r\n")) != std::string::npos) {
                const size_t at = in.find("content-length: ");
                length = at == std::string::npos ? 0 : strtoul(in.c_str() + at + 16, nullptr, 10);
            }
        }
        const std::string head = in.substr(0, end + 2), body = in.substr(end + 4);
        const size_t sp = head.find(' '), sp2 = head.find(' ', sp + 1);
        const std::string method = head.substr(0, sp), target = head.substr(sp + 1, sp2 - sp - 1);
        const size_t q = target.find('?');
        const std::string path = target.substr(0, q), query = q == std::string::npos ? "" : target.substr(q + 1);
        auto header = [&](const std::string &name) {
            const size_t at = head.find("\r\n" + name + ": ");
            const size_t from = at + name.size() + 4;
            return at == std::string::npos ? std::string() : head.substr(from, head.find("\r\n", from) - from);
        };
        char hash[65];
        pp_sha256_hex(body.data(), body.size(), hash);
        const bool signed_right =
            header("x-amz-content-sha256") == hash &&
            header("authorization") ==
                levee::s3_authorization(method, path, query,
                                        { { "host", header("host") }, { "x-amz-content-sha256", hash }, { "x-amz-date", header("x-amz-date") } },
                                        hash, "xx-test-1", "AK", "SK");
        std::lock_guard<std::mutex> g(mu);
        asked.push_back(method + " " + target);
        std::string status = "200 OK", out, extra;
        if (!signed_right)
            status = "403 Forbidden", out = "<Error><Code>SignatureDoesNotMatch</Code></Error>";
        else if (method == "POST" && query == "uploads=")
            out = "<InitiateMultipartUploadResult><UploadId>up/1</UploadId></InitiateMultipartUploadResult>";
        else if (method == "PUT" && query.rfind("partNumber=", 0) == 0) {
            const int n = atoi(query.c_str() + 11);
            parts[n] = body;
            extra = "ETag: \"part" + std::to_string(n) + "\"\r\n";
        } else if (method == "POST" && query.rfind("uploadId=up%2F1", 0) == 0) {
            std::string all;
            for (const auto &[n, p] : parts) {
                CHECK(body.find("<ETag>\"part" + std::to_string(n) + "\"</ETag>") != std::string::npos);
                all += p;
            }
            objects[path] = all;
            parts.clear();
            out = "<CompleteMultipartUploadResult/>";
        } else if (method == "PUT")
            objects[path] = body;
        else if (method == "DELETE")
            objects.erase(path), status = "204 No Content";
        const std::string reply = "HTTP/1.1 " + status + "\r\n" + extra + "Content-Length: " + std::to_string(out.size()) +
                                  "\r\nConnection: close\r\n\r\n" + out;
        send(c, reply.data(), reply.size(), MSG_NOSIGNAL);
    }
};

int main()
{
    /* the signature of AWS's own example ("GET Object", Signature Version 4 for S3) */
    const std::string empty = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    const std::string auth = levee::s3_authorization(
        "GET", "/test.txt", "",
        { { "host", "examplebucket.s3.amazonaws.com" }, { "range", "bytes=0-9" }, { "x-amz-content-sha256", empty },
          { "x-amz-date", "20130524T000000Z" } },
        empty, "us-east-1", "AKIAIOSFODNN7EXAMPLE", "wJalrXUtnFEMI/K7MDENG/bPxRfiCYEXAMPLEKEY");
    CHECK(auth.find("Signature=f0e8bdb87c964420e857bd35b5d6ed310bd44f0170aba48dd91039c6036bdb41") != std::string::npos);

    char tmp[] = "/tmp/levee-snapshot-test-XXXXXX";
    const std::string root = mkdtemp(tmp), node = root + "/data/node";
    const std::string deep = "copy/ab/" + std::string(120, 'x'); /* longer than tar's own name field */
    write(node + "/backups/pc.1.puddle", std::string(3000, 'b'));
    write(node + "/" + deep, "copied");
    write(node + "/state/lagoon/owner.json", "{}");
    write(node + "/state/lagoon/code.json", "secret");
    write(node + "/state/node-key", "secret");
    write(node + "/backups/pc.2.puddle.part", "half");

    std::string err;
    CHECK(levee::write_tar(root + "/data", root + "/one.tar", err));
    fs::create_directories(root + "/out");
    CHECK(system(("tar -xf " + root + "/one.tar -C " + root + "/out").c_str()) == 0);
    CHECK(read(root + "/out/node/backups/pc.1.puddle") == std::string(3000, 'b'));
    CHECK(read(root + "/out/node/" + deep) == "copied");
    CHECK(fs::exists(root + "/out/node/state/lagoon/owner.json"));
    CHECK(!fs::exists(root + "/out/node/state/node-key") && !fs::exists(root + "/out/node/state/lagoon/code.json") &&
          !fs::exists(root + "/out/node/backups/pc.2.puddle.part"));

    /* to a folder, the newest two kept */
    Config cfg;
    cfg.data_dir = root + "/data";
    cfg.snapshots.dir = root + "/disk";
    cfg.snapshots.keep = 2;
    for (int i = 0; i < 3; i++)
        CHECK(levee::take_snapshot(cfg, 1800000000000LL + i * 3600000LL, err));
    int files = 0;
    for (const auto &e : fs::directory_iterator(root + "/disk"))
        files += e.path().extension() == ".tar";
    CHECK(files == 2);

    /* to S3, whole and in parts, old ones deleted */
    S3 s3;
    s3.start();
    cfg.snapshots.dir.clear();
    cfg.snapshots.keep = 1;
    cfg.snapshots.s3.host = "127.0.0.1";
    cfg.snapshots.s3.port = s3.port;
    cfg.snapshots.s3.tls = false;
    cfg.snapshots.s3.region = "xx-test-1";
    cfg.snapshots.s3.bucket = "b";
    cfg.snapshots.s3.prefix = "my levee/";
    cfg.snapshots.s3.access_key = "AK";
    cfg.snapshots.s3.secret_key = "SK";
    CHECK(levee::take_snapshot(cfg, 1800000000000LL, err));
    CHECK(s3.objects.size() == 1 && s3.objects.begin()->first.rfind("/b/my%20levee/levee-", 0) == 0);
    cfg.snapshots.s3.part_bytes = 2000;
    CHECK(levee::take_snapshot(cfg, 1800003600000LL, err));
    CHECK(s3.objects.size() == 1);
    write(root + "/back.tar", s3.objects.begin()->second);
    fs::create_directories(root + "/out2");
    CHECK(system(("tar -xf " + root + "/back.tar -C " + root + "/out2").c_str()) == 0);
    CHECK(read(root + "/out2/node/backups/pc.1.puddle") == std::string(3000, 'b'));
    CHECK(!fs::exists(cfg.data_dir + "/snapshot.tar"));
    cfg.snapshots.s3.secret_key = "wrong";
    CHECK(!levee::take_snapshot(cfg, 1800007200000LL, err) && err.find("SignatureDoesNotMatch") != std::string::npos);
    s3.stop();

    /* the settings */
    const std::string yaml = root + "/levee.yaml";
    write(yaml, "address: a.example:443\ndata_dir: /tmp/x\nroles: [store]\nsnapshots:\n  dir: /mnt/s\n  every_hours: 6\n"
                "  s3:\n    endpoint: https://s3.example.com:9000/\n    bucket: b\n    access_key: a\n    secret_key: s\n");
    Config read_back;
    CHECK(levee::load_config(yaml, read_back, err));
    CHECK(read_back.snapshots.dir == "/mnt/s" && read_back.snapshots.every_hours == 6 && read_back.snapshots.s3.host == "s3.example.com" &&
          read_back.snapshots.s3.port == 9000 && read_back.snapshots.s3.tls);
    Config relay_only;
    write(yaml, "address: a.example:443\ndata_dir: /tmp/x\nsnapshots:\n  dir: /mnt/s\n");
    CHECK(!levee::load_config(yaml, relay_only, err) && err.find("store") != std::string::npos);

    fs::remove_all(root);
    return finish("snapshot");
}
