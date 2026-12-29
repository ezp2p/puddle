#pragma once

/* HTTPS for a Node: one request per connection, as a Puddle serves them (http/serve.h), with a self-signed certificate in
 * the data folder. No certificate is checked by anyone: TLS only carries what is sealed (spec/09). */

#include "node.h"

#include "platform/net.h"

#include <condition_variable>
#include <thread>

typedef struct ssl_ctx_st SSL_CTX;

namespace lagoon {

class Server {
public:
    explicit Server(Node &node) : node_(node) {}
    ~Server() { stop(); }
    /* Listen, and keep the node up to date, on threads of its own. False with the reason in `err`. */
    bool start(const Config &cfg, std::string *err);
    /* Stop taking connections and finish those being answered. */
    void stop();
    /* For a stop signal: wakes wait(). */
    void ask_to_stop();
    void wait();

private:
    void accept_loop();
    void serve(puddle_sock sock);

    Node &node_;
    SSL_CTX *tls_ = nullptr;
    puddle_sock listener_ = PUDDLE_SOCK_NONE;
    puddle_waker stop_{ PUDDLE_SOCK_NONE, PUDDLE_SOCK_NONE };
    std::thread accept_, tick_;
    std::mutex mu_;
    std::condition_variable changed_;
    int active_ = 0;
    bool stopping_ = false, asked_ = false;
};

} // namespace lagoon
