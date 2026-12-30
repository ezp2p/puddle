#ifndef PUDDLE_SEND_H
#define PUDDLE_SEND_H

/* One signed, sealed HTTPS request to another program (the protocol's spec/02 and spec/09). The caller brings the signer.
 *
 * TLS only carries it. No certificate is checked, compared or remembered, so a peer behind a reverse proxy, or on a certificate
 * that changes every day, is reached the same. The body is sealed to the peer's sealing key (`seal_pub`) and the answer comes
 * back sealed to us; the request is signed, which proves us to them; and their answer carries a signed receipt, which proves
 * them to us: given the key we hold for them (`peer_pub`), it is checked here.
 *
 * Addresses come from strangers (a link, a request), so the ones that can only be a mistake or a probe are
 * refused before connecting: unspecified, multicast, broadcast and link-local (which includes the cloud
 * metadata address). Loopback and private ranges stay allowed, since friends on one network are normal. */

#include "base/address.h"
#include "base/delivery.h"
#include "http/verify.h"
#include "platform/net.h"

typedef struct ssl_st SSL; /* OpenSSL's. Its headers would bring in windows.h, whose macros take names pool/ uses */

#ifdef __cplusplus
extern "C" {
#endif

#define PUDDLE_NET_BODY_MAX (64u * 1024)

typedef struct {
    int connect_timeout_s;    /* 0 = 8 */
    int io_timeout_s;         /* each read or write; 0 = 10 */
    int total_timeout_s;      /* the whole call; 0 = 30 */
    size_t max_body;          /* the largest answer to accept; 0 = PUDDLE_NET_BODY_MAX. Larger ones fail rather than fill memory. */
    const unsigned char *peer_pub; /* a Puddle's current signing key: their answer must carry their receipt. NULL = not checked. */
    /* Their sealing key (spec/09): the body is sealed to it and the answer opened, so whatever carries it reads nothing. NULL =
     * sent as it is, which only a first request to a bare address does. */
    const unsigned char *seal_pub;
    /* Told the connection once it is made, and PUDDLE_SOCK_NONE just before it is closed, so another thread can end a call
     * that is waiting (puddle_sock_cut): a Pond holds a request for events open for up to 25 seconds. NULL = not told. */
    void (*on_socket)(void *user, puddle_sock s);
    void *user;
    /* Their Levee (spec/06), as their address record named it: a custody receipt it signs for this request counts as delivered
     * (`custody` in the reply). NULL = none. */
    const char *peer_levee_id;
    const unsigned char *peer_levee_key;
    /* A Levee to send through (spec/06, "Going out"): its address, its id, and who signs the outside of it. NULL = direct. */
    const puddle_address *via;
    const char *via_id;
    const pp_signer *via_signer;
    /* The signature's header when it is not X-Puddle-Signature (a Puddle's own requests to its Levee use "X-Levee-Signature"),
     * and more lines for the head ("" or lines each ending \r\n). */
    const char *sig_header;
    const char *extra_headers;
    int unsigned_request; /* says nothing of who asks: not signed, not sealed (whoever answers must prove itself in what it says) */
    const char *content_type; /* the body's, when it is not JSON (or sealed); NULL = as usual */
} puddle_send_opts;

#define PUDDLE_NET_BODY_MAX (64u * 1024)

/* POST or GET `target` at `addr`, signed by `signer` for `peer_id`. `body` is sent as JSON (NULL/0 for none). `signer` may be
 * NULL only for an `unsigned_request`. Never fails to fill `out`; always puddle_net_reply_free() it. */
void puddle_net_send(const puddle_address *addr, const char *method, const char *target, const void *body, size_t body_len,
                     const pp_signer *signer, const char *peer_id, const puddle_send_opts *opts, puddle_net_reply *out);

/* Would we dial this address? (resolved addresses are checked the same way.) For tests and for callers who
 * want to say no early. */
int puddle_net_host_dialable(const char *host);

/* For addresses that arrive from someone else: is this host an acceptable thing to record? A numeric address we would
 * never dial (unspecified, multicast, link-local...) is not; a name is accepted, since judging it would mean a lookup, and
 * the client checks what it resolves to when it comes to connect. */
int puddle_net_host_plausible(const char *host);

/* Under puddle_net_send, for a caller with a request of its own to make. A connected blocking socket to an address we will
 * dial, or PUDDLE_SOCK_NONE with the result and a reason in `r`; and SSL_write until it is all gone (0 or -1). */
puddle_sock puddle_net_dial(const puddle_address *addr, int connect_s, int io_s, int64_t deadline, puddle_net_reply *r);
int puddle_net_send_all(SSL *ssl, const char *p, size_t n);

#ifdef __cplusplus
}
#endif
#endif
