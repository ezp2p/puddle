#include "server.h"

#include "base/log.h"
#include "http/serve.h"
#include "http/tls.h"

#include <cerrno>
#include <chrono>
#include <cstring>
#include <system_error>

namespace lagoon {

static constexpr int IO_TIMEOUT_SEC = 10, REQUEST_DEADLINE_SEC = 60;
/* one thread each: what stops a flood of connections taking all the memory (as a Puddle's server) */
static constexpr int MAX_CONNECTIONS = 128;

static int ssl_read(void *io, void *buf, size_t cap)
{
    SSL *ssl = (SSL *)io;
    errno = 0;
    int n = SSL_read(ssl, buf, (int)cap);
    if (n > 0)
        return n;
    int e = errno;
    if (SSL_get_error(ssl, n) == SSL_ERROR_ZERO_RETURN)
        return 0;
    return (e == EAGAIN || e == EWOULDBLOCK) ? -1 : 0;
}

static int ssl_write(void *io, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    while (len) {
        int w = SSL_write((SSL *)io, p, (int)len);
        if (w <= 0)
            return -1;
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

bool Server::start(const Config &cfg, std::string *err)
{
    char why[300] = "";
    tls_ = puddle_tls_context(cfg.data_dir.c_str(), why, sizeof why);
    /* "::" is both families where the machine has IPv6; one without it at all gets IPv4 */
    bool bound = tls_ && (puddle_sock_listen(cfg.listen.c_str(), cfg.port, &listener_, why, sizeof why) == 0 ||
                          (cfg.listen == "::" && puddle_sock_listen("0.0.0.0", cfg.port, &listener_, why, sizeof why) == 0));
    if (!bound ||
        puddle_waker_open(&stop_) != 0) {
        *err = why[0] ? why : "cannot set up the listener";
        return false;
    }
    accept_ = std::thread([this] { accept_loop(); });
    tick_ = std::thread([this] {
        std::unique_lock<std::mutex> hold(mu_);
        while (!changed_.wait_for(hold, std::chrono::milliseconds(500), [this] { return stopping_; })) {
            hold.unlock();
            node_.tick();
            hold.lock();
        }
    });
    return true;
}

void Server::accept_loop()
{
    for (;;) {
        puddle_sock socks[2] = { listener_, stop_.read_end };
        int which[2];
        int ready = puddle_sock_poll(socks, 2, -1, which);
        if (ready < 0 || which[1] || which[0] == 2) {
            if (!which[1])
                puddle_log(PUDDLE_LOG_CRITICAL, "stopping: the listening socket failed");
            ask_to_stop();
            return;
        }
        if (!which[0])
            continue;
        char peer[64];
        int out_of_fds;
        puddle_sock sock = puddle_sock_accept(listener_, IO_TIMEOUT_SEC, peer, sizeof peer, &out_of_fds);
        if (sock == PUDDLE_SOCK_NONE) {
            if (out_of_fds)
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }
        std::unique_lock<std::mutex> hold(mu_);
        if (active_ >= MAX_CONNECTIONS) {
            puddle_sock_close(sock);
            continue;
        }
        active_++;
        hold.unlock();
        try {
            std::thread([this, sock] { serve(sock); }).detach();
        } catch (const std::system_error &e) {
            puddle_log(PUDDLE_LOG_ERROR, "cannot start a connection thread: %s", e.what());
            puddle_sock_close(sock);
            hold.lock();
            active_--;
        }
    }
}

void Server::serve(puddle_sock sock)
{
    SSL *ssl = SSL_new(tls_);
    if (ssl && SSL_set_fd(ssl, puddle_sock_fd(sock)) == 1 && SSL_accept(ssl) == 1) {
        puddle_http_handler h = {};
        h.user = &node_;
        h.deadline_seconds = REQUEST_DEADLINE_SEC;
        h.body_limit = [](void *user, const puddle_request *req, int) { return ((Node *)user)->body_limit(*req); };
        h.route_big = [](void *user, const puddle_request *req, int, const unsigned char *body, size_t len, char *out, size_t cap,
                         int *status, puddle_big *big) {
            try {
                return ((Node *)user)->respond(*req, body, len, out, cap, status, big);
            } catch (const std::exception &e) {
                puddle_log(PUDDLE_LOG_ERROR, "%s %s: %s", req->method, req->path, e.what());
                *status = 500;
                return puddle_http_error(500, out, cap);
            }
        };
        puddle_io io = {};
        io.read = ssl_read;
        io.write = ssl_write;
        io.io = ssl;
        puddle_serve_info info;
        puddle_http_serve(&h, &io, &info);
        if (info.status)
            puddle_log(PUDDLE_LOG_DEBUG, "%s %s -> %d", info.method, info.path, info.status);
        SSL_shutdown(ssl);
        puddle_sock_finish(sock);
    }
    SSL_free(ssl);
    puddle_sock_close(sock);
    std::lock_guard<std::mutex> hold(mu_);
    active_--;
    changed_.notify_all();
}

void Server::ask_to_stop()
{
    std::lock_guard<std::mutex> hold(mu_);
    asked_ = true;
    changed_.notify_all();
}

void Server::wait()
{
    std::unique_lock<std::mutex> hold(mu_);
    while (!asked_) /* a stop signal only sets a flag and wakes the accept loop, which tells us */
        changed_.wait(hold);
}

void Server::stop()
{
    if (!accept_.joinable())
        return;
    puddle_waker_wake(&stop_);
    accept_.join();
    {
        std::lock_guard<std::mutex> hold(mu_);
        stopping_ = true;
        changed_.notify_all();
    }
    tick_.join();
    std::unique_lock<std::mutex> hold(mu_);
    changed_.wait(hold, [this] { return active_ == 0; });
    hold.unlock();
    puddle_sock_close(listener_);
    puddle_waker_close(&stop_);
    SSL_CTX_free(tls_);
    tls_ = nullptr;
}

} // namespace lagoon
