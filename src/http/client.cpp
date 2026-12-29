#include "http/client.h"

#include "core/auth.h"
#include "core/levee.h"
#include "platform/clock.h"

#include <openssl/crypto.h>
#include <openssl/ssl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void why(puddle_net_reply *r, puddle_net_result res, const char *fmt, ...)
{
    r->result = res;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->reason, sizeof r->reason, fmt, ap);
    va_end(ap);
}

void puddle_net_request(const puddle_address *addr, const char *method, const char *target, const void *body,
                        size_t body_len, puddle_identity *me, const char *peer_id, const puddle_net_opts *opts,
                        puddle_net_reply *out)
{
    const puddle_net_opts o = opts ? *opts : puddle_net_opts{};
    pp_signer mine = {}, device = {};
    char id[PUDDLE_USER_ID_LEN + 1];
    puddle_devkey dev;
    if (me)
        puddle_identity_signer(me, id, &mine);
    const pp_signer *signer = me ? &mine : nullptr;
    if (o.as_device && o.seal_pub) {
        dev = *o.as_device;
        device.id = dev.id;
        memcpy(device.pub, dev.pub, sizeof device.pub);
        device.sign = puddle_devkey_sign;
        device.user = &dev;
        signer = &device;
    }

    puddle_send_opts s = {};
    s.connect_timeout_s = o.connect_timeout_s;
    s.io_timeout_s = o.io_timeout_s;
    s.total_timeout_s = o.total_timeout_s;
    s.max_body = o.max_body;
    s.peer_pub = o.peer_pub;
    s.seal_pub = o.seal_pub;
    s.on_socket = o.on_socket;
    s.user = o.user;
    s.peer_levee_id = o.peer_levee_id;
    s.peer_levee_key = o.peer_levee_key;
    s.sig_header = o.sig_header;
    s.extra_headers = o.extra_headers;
    s.unsigned_request = o.unsigned_request;
    s.content_type = o.content_type;
    /* behind a Levee, everything goes out through it (spec/06, "Going out") */
    puddle_levee_state lv;
    if (!o.direct && puddle_levee_current(&lv)) {
        s.via = &lv.address;
        s.via_id = lv.id;
        s.via_signer = me ? &mine : nullptr;
    }
    puddle_net_send(addr, method, target, body, body_len, signer, peer_id, &s, out);
    OPENSSL_cleanse(&dev, sizeof dev);
}

/* ---- the owner, at a terminal on this computer ---- */

static void local_request(const puddle_config *cfg, const char *token, const char *method, const char *target, const char *body,
                          puddle_net_reply *out);

void puddle_owner_request(const puddle_config *cfg, const char *method, const char *target, const char *body, puddle_net_reply *out)
{
    memset(out, 0, sizeof *out);
    char token[65];
    if (puddle_auth_read_token(cfg->data_dir, token) != 0) {
        why(out, PUDDLE_NET_FAILED, "cannot read the owner token in %s: is this Puddle set up and running, and are you its user?",
            cfg->data_dir);
        return;
    }
    local_request(cfg, token, method, target, body, out);
    OPENSSL_cleanse(token, sizeof token);
}

void puddle_open_request(const puddle_config *cfg, const char *method, const char *target, const char *body, puddle_net_reply *out)
{
    memset(out, 0, sizeof *out);
    local_request(cfg, "", method, target, body, out);
}

static void local_request(const puddle_config *cfg, const char *token, const char *method, const char *target, const char *body,
                          puddle_net_reply *out)
{
    /* "every interface" is reached on loopback */
    const char *host = !strcmp(cfg->address, "0.0.0.0") || !cfg->address[0] ? "127.0.0.1" : !strcmp(cfg->address, "::") ? "::1" : cfg->address;
    puddle_address addr;
    memset(&addr, 0, sizeof addr);
    snprintf(addr.host, sizeof addr.host, "%s", host);
    addr.port = cfg->port;
    snprintf(addr.address, sizeof addr.address, strchr(host, ':') ? "[%s]:%u" : "%s:%u", host, (unsigned)cfg->port);
    int64_t deadline = puddle_mono_ms() + 15000;
    puddle_sock sock = puddle_net_dial(&addr, 5, 10, deadline, out);
    if (sock == PUDDLE_SOCK_NONE) {
        char detail[sizeof out->reason];
        snprintf(detail, sizeof detail, "%s", out->reason);
        why(out, PUDDLE_NET_OFFLINE, "this Puddle isn't running at %s (%s)", addr.address, detail);
        return;
    }
    SSL_CTX *ctx = SSL_CTX_new(TLS_client_method());
    SSL *ssl = ctx ? SSL_new(ctx) : NULL;
    char *raw = NULL;
    size_t len = 0, cap = PUDDLE_NET_BODY_MAX + 8192;
    if (!ssl || SSL_set_fd(ssl, puddle_sock_fd(sock)) != 1 || SSL_connect(ssl) != 1) {
        why(out, PUDDLE_NET_FAILED, "cannot start TLS with %s", addr.address);
        goto done;
    }
    {
        char head[1024];
        size_t bl = body ? strlen(body) : 0;
        int hn = snprintf(head, sizeof head,
                          "%s %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: puddled\r\n%s%s%s"
                          "Content-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                          method, target, addr.address, *token ? "Authorization: Bearer " : "", token, *token ? "\r\n" : "", bl);
        if (hn <= 0 || (size_t)hn >= sizeof head || puddle_net_send_all(ssl, head, (size_t)hn) != 0 || (bl && puddle_net_send_all(ssl, body, bl) != 0)) {
            why(out, PUDDLE_NET_FAILED, "could not send the request to %s", addr.address);
            goto done;
        }
    }
    raw = (char *)malloc(cap + 1);
    while (raw && len < cap && puddle_mono_ms() < deadline) {
        int n = SSL_read(ssl, raw + len, (int)(cap - len));
        if (n <= 0)
            break; /* Connection: close: the end of the answer */
        len += (size_t)n;
    }
    if (!raw) {
        why(out, PUDDLE_NET_FAILED, "out of memory");
        goto done;
    }
    raw[len] = '\0';
    {
        int status = 0;
        char *e = strstr(raw, "\r\n\r\n");
        if (!e || sscanf(raw, "HTTP/1.%*d %d", &status) != 1) {
            why(out, PUDDLE_NET_FAILED, "%s did not answer as a Puddle does", addr.address);
            goto done;
        }
        out->result = PUDDLE_NET_OK;
        out->status = status;
        out->body_len = len - (size_t)(e + 4 - raw);
        out->body = (char *)malloc(out->body_len + 1);
        if (out->body) {
            memcpy(out->body, e + 4, out->body_len);
            out->body[out->body_len] = '\0';
        }
    }
done:
    free(raw);
    if (ssl) {
        SSL_shutdown(ssl);
        SSL_free(ssl);
    }
    if (ctx)
        SSL_CTX_free(ctx);
    puddle_sock_close(sock);
}
