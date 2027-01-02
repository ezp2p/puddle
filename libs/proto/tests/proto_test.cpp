/* libpuddle-proto against the protocol's vectors (../vectors), RFC 9180's own, and round trips of everything else.
 * With PP_WRITE_VECTORS=<the vectors folder> it writes levee.json, chains.json, history.json, unlock.json and pond_keys.json afresh (only when the protocol
 * changes). */

#include "puddle_proto.h"
#include "../src/json.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <string>
#include <vector>

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static size_t unhex(const char *s, unsigned char *out)
{
    size_t n = 0;
    for (; s[0] && s[1]; s += 2) {
        unsigned v;
        sscanf(s, "%2x", &v);
        out[n++] = (unsigned char)v;
    }
    return n;
}

static int same_hex(const unsigned char *b, size_t len, const char *hex)
{
    unsigned char want[256];
    return unhex(hex, want) == len && memcmp(b, want, len) == 0;
}

static std::string hexs(const unsigned char *b, size_t n)
{
    std::string s(2 * n, '\0');
    pp_hex_encode(b, (unsigned)n, &s[0]);
    s.resize(2 * n);
    return s;
}

static std::string slurp(const std::string &path)
{
    std::string s;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return s;
    char buf[65536];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        s.append(buf, n);
    fclose(f);
    return s;
}

static std::string str(const char *json, size_t len, const char *key)
{
    pp_span v;
    static char buf[1 << 16];
    if (pp_json_member(json, len, key, &v) != 0 || pp_json_string(v, buf, sizeof buf) != 0)
        return "";
    return buf;
}

static int64_t num(const char *json, size_t len, const char *key)
{
    pp_span v;
    int64_t n = -1;
    if (pp_json_member(json, len, key, &v) != 0 || pp_json_int64(v, &n) != 0)
        return -1;
    return n;
}

static std::vector<pp_span> items(const char *json, size_t len, const char *key)
{
    std::vector<pp_span> out;
    pp_span arr, it;
    size_t cur = 0;
    if (pp_json_member(json, len, key, &arr) != 0)
        return out;
    while (pp_json_array_next(arr, &cur, &it) == 1)
        out.push_back(it);
    return out;
}

static pp_span member(const char *json, size_t len, const char *key)
{
    pp_span v = { "", 0 };
    pp_json_member(json, len, key, &v);
    return v;
}

static void test_rfc9180(void)
{
    unsigned char info[64], ikm_e[32], ikm_r[32], sk_e[32], pk_e[32], sk_r[32], pk_r[32], enc[32];
    size_t info_len = unhex("4f6465206f6e2061204772656369616e2055726e", info);
    unhex("909a9b35d3dc4713a5e72a4da274b55d3d3821a37e5d099e74a647db583a904b", ikm_e);
    unhex("1ac01f181fdf9f352797655161c58b75c656a6cc2716dcb66372da835542e1df", ikm_r);

    CHECK(pp_x25519_derive(ikm_e, 32, sk_e, pk_e) == 0);
    CHECK(same_hex(sk_e, 32, "f4ec9b33b792c372c1d2c2063507b684ef925b8c75a42dbcbf57d63ccd381600"));
    CHECK(same_hex(pk_e, 32, "1afa08d3dec047a643885163f1180476fa7ddb54c6a8029ea33f95796bf2ac4a"));
    CHECK(pp_x25519_derive(ikm_r, 32, sk_r, pk_r) == 0);
    CHECK(same_hex(sk_r, 32, "8057991eef8f1f1af18f4a9491d16a1ce333f695d4db8e38da75975c4478e0fb"));
    CHECK(same_hex(pk_r, 32, "4310ee97d88cc1f088a5576c77ab0cf5c3ac797f3d95139c6c84b5429c59662a"));

    pp_hpke s, r;
    CHECK(pp_hpke_sender_with(sk_e, pk_r, info, info_len, enc, &s) == 0);
    CHECK(same_hex(enc, 32, "1afa08d3dec047a643885163f1180476fa7ddb54c6a8029ea33f95796bf2ac4a"));
    CHECK(same_hex(s.key, 32, "ad2744de8e17f4ebba575b3f5f5a8fa1f69c2a07f6e7500bc60ca6e3e3ec1c91"));
    CHECK(same_hex(s.base_nonce, 12, "5c4d98150661b848853b547f"));
    CHECK(same_hex(s.exporter, 32, "a3b010d4994890e2c6968a36f64470d3c824c8f5029942feb11e7a74b2921922"));
    CHECK(pp_hpke_receiver(enc, sk_r, info, info_len, &r) == 0);
    CHECK(memcmp(s.key, r.key, 32) == 0 && memcmp(s.base_nonce, r.base_nonce, 12) == 0 && memcmp(s.exporter, r.exporter, 32) == 0);

    /* encryptions: sequence numbers 0, 1, 2, 4, 255, 256 */
    static const struct { unsigned seq; const char *aad, *ct; } enc_vectors[] = {
        { 0, "436f756e742d30", "1c5250d8034ec2b784ba2cfd69dbdb8af406cfe3ff938e131f0def8c8b60b4db21993c62ce81883d2dd1b51a28" },
        { 1, "436f756e742d31", "6b53c051e4199c518de79594e1c4ab18b96f081549d45ce015be002090bb119e85285337cc95ba5f59992dc98c" },
        { 2, "436f756e742d32", "71146bd6795ccc9c49ce25dda112a48f202ad220559502cef1f34271e0cb4b02b4f10ecac6f48c32f878fae86b" },
        { 4, "436f756e742d34", "63357a2aa291f5a4e5f27db6baa2af8cf77427c7c1a909e0b37214dd47db122bb153495ff0b02e9e54a50dbe16" },
        { 255, "436f756e742d323535", "18ab939d63ddec9f6ac2b60d61d36a7375d2070c9b683861110757062c52b8880a5f6b3936da9cd6c23ef2a95c" },
        { 256, "436f756e742d323536", "7a4a13e9ef23978e2c520fd4d2e757514ae160cd0cd05e556ef692370ca53076214c0c40d4c728d6ed9e727a5b" },
    };
    unsigned char pt[64], aad[16], ct[128], back[128];
    size_t pt_len = unhex("4265617574792069732074727574682c20747275746820626561757479", pt);
    for (size_t i = 0; i < sizeof enc_vectors / sizeof enc_vectors[0]; i++) {
        size_t aad_len = unhex(enc_vectors[i].aad, aad);
        s.seq = r.seq = enc_vectors[i].seq;
        CHECK(pp_hpke_seal(&s, aad, aad_len, pt, pt_len, ct) == 0);
        CHECK(same_hex(ct, pt_len + PP_SEAL_TAG_LEN, enc_vectors[i].ct));
        CHECK(pp_hpke_open(&r, aad, aad_len, ct, pt_len + PP_SEAL_TAG_LEN, back) == 0 && memcmp(back, pt, pt_len) == 0);
        CHECK(s.seq == enc_vectors[i].seq + 1 && r.seq == s.seq);
    }

    /* exports */
    unsigned char out[32], label[16];
    CHECK(pp_hpke_export(&s, "", 0, out, 32) == 0);
    CHECK(same_hex(out, 32, "4bbd6243b8bb54cec311fac9df81841b6fd61f56538a775e7c80a9f40160606e"));
    label[0] = 0;
    CHECK(pp_hpke_export(&s, label, 1, out, 32) == 0);
    CHECK(same_hex(out, 32, "8c1df14732580e5501b00f82b10a1647b40713191b7c1240ac80e2b68808ba69"));
    size_t ll = unhex("54657374436f6e74657874", label);
    CHECK(pp_hpke_export(&r, label, ll, out, 32) == 0);
    CHECK(same_hex(out, 32, "5acb09211139c43b3090489a9da433e8a30ee7188ba8b0a9a1ccf0c229283e53"));
}

/* ------------------------------------------------------------------ the protocol's vectors */

static std::string vectors_dir;

static void test_signatures(void)
{
    std::string j = slurp(vectors_dir + "/signatures.json");
    CHECK(!j.empty());
    const char *t = j.c_str();
    size_t n = j.size();
    int64_t now = num(t, n, "now_ms");
    pp_span snd = member(t, n, "sender"), rsp = member(t, n, "responder");
    std::string sid = str(snd.p, snd.len, "id"), rid = str(rsp.p, rsp.len, "id");
    static unsigned char spub[32], rpub[32];
    unhex(str(snd.p, snd.len, "public_key").c_str(), spub);
    unhex(str(rsp.p, rsp.len, "public_key").c_str(), rpub);
    struct Look { std::string id; const unsigned char *pub; } look = { sid, spub };
    auto lookup = [](void *u, const char *id, const char *kid, unsigned char out[32]) -> int {
        Look *l = (Look *)u;
        char k[65];
        pp_key_id(l->pub, k);
        if (l->id != id || strcmp(k, kid) != 0)
            return 0;
        memcpy(out, l->pub, 32);
        return 1;
    };
    int count = 0;
    for (pp_span it : items(t, n, "requests")) {
        std::string body = str(it.p, it.len, "body"), expect = str(it.p, it.len, "expect");
        std::string who = str(it.p, it.len, "checked_by");
        pp_span any = member(it.p, it.len, "accepts_any");
        bool accepts_any = any.len == 4 && !memcmp(any.p, "true", 4);
        pp_authn a = pp_reqsig_authenticate(str(it.p, it.len, "header").c_str(), str(it.p, it.len, "method").c_str(),
                                            str(it.p, it.len, "target").c_str(), body.data(), body.size(), who.c_str(), lookup, &look,
                                            NULL, now, NULL);
        if (a == PP_AUTHN_REJECT && accepts_any)
            a = pp_reqsig_authenticate(str(it.p, it.len, "header").c_str(), str(it.p, it.len, "method").c_str(),
                                       str(it.p, it.len, "target").c_str(), body.data(), body.size(), PP_RECIPIENT_ANY, lookup, &look,
                                       NULL, now, NULL);
        const char *got = a == PP_AUTHN_OK ? "ok" : a == PP_AUTHN_SKEW ? "clock_skew" : "reject";
        if (expect != got)
            fprintf(stderr, "request vector \"%s\": want %s, got %s\n", str(it.p, it.len, "name").c_str(), expect.c_str(), got);
        CHECK(expect == got);
        count++;
    }
    for (pp_span it : items(t, n, "receipts")) {
        std::string body = str(it.p, it.len, "body"), expect = str(it.p, it.len, "expect");
        char h[65];
        pp_sha256_hex(body.data(), body.size(), h);
        pp_receipt_check c = pp_receipt_verify(str(it.p, it.len, "header").c_str(), rid.c_str(), rpub, str(it.p, it.len, "nonce").c_str(),
                                               (int)num(it.p, it.len, "status"), h);
        const char *got = c == PP_RECEIPT_OK ? "ok" : c == PP_RECEIPT_MISSING ? "missing" : c == PP_RECEIPT_WRONG_KEY ? "wrong_key" : "bad";
        if (expect != got)
            fprintf(stderr, "receipt vector \"%s\": want %s, got %s\n", str(it.p, it.len, "name").c_str(), expect.c_str(), got);
        CHECK(expect == got);
        count++;
    }
    CHECK(count >= 10);
}

static void test_devices(void)
{
    std::string j = slurp(vectors_dir + "/devices.json");
    CHECK(!j.empty());
    int count = 0;
    for (pp_span it : items(j.c_str(), j.size(), "devices")) {
        unsigned char seed[32], pub[32];
        char id[PP_ID_LEN + 1];
        unhex(str(it.p, it.len, "seed").c_str(), seed);
        CHECK(pp_ed25519_public(seed, pub) == 0);
        CHECK(hexs(pub, 32) == str(it.p, it.len, "public_key"));
        pp_key_id_b32(PP_LABEL_DEVICE, pub, id);
        CHECK(str(it.p, it.len, "id") == id);
        count++;
    }
    CHECK(count > 0);
}

/* ------------------------------------------------------------------ chains: made here from fixed seeds */

struct Keys {
    unsigned char sign[32], enc_sk[32], enc_pk[32], roll[32];
};

static void keys_from(int n, Keys &k)
{
    for (int i = 0; i < 32; i++) {
        k.sign[i] = (unsigned char)(n * 3 + i);
        k.roll[i] = (unsigned char)(n * 5 + 2 * i + 1);
    }
    unsigned char ikm[32];
    for (int i = 0; i < 32; i++)
        ikm[i] = (unsigned char)(n * 7 + i + 9);
    pp_x25519_derive(ikm, 32, k.enc_sk, k.enc_pk);
}

static std::string b64(const unsigned char *b, size_t n)
{
    char out[200];
    pp_base64_encode(b, n, out, sizeof out);
    return out;
}

static std::string sig_of(const unsigned char seed[32], const std::string &rec)
{
    unsigned char s[64];
    pp_ed25519_sign(seed, rec.data(), rec.size(), s);
    return b64(s, 64);
}

static std::string pub_of(const unsigned char seed[32])
{
    unsigned char p[32];
    pp_ed25519_public(seed, p);
    return b64(p, 32);
}

static std::string commit_of(const unsigned char seed[32])
{
    unsigned char p[32];
    char h[65];
    pp_ed25519_public(seed, p);
    pp_sha256_hex(p, 32, h);
    return h;
}

static std::string chain_two(std::string *head_hash1)
{
    Keys a, b;
    keys_from(1, a);
    keys_from(2, b);
    std::string r0 = "{\"type\":\"identity.inception\",\"seq\":0,\"signing\":\"" + pub_of(a.sign) + "\",\"encryption\":\"" + b64(a.enc_pk, 32) +
                     "\",\"next\":\"" + commit_of(a.roll) + "\",\"ts\":1760000000000}";
    char h0[65];
    pp_sha256_hex(r0.data(), r0.size(), h0);
    std::string r1 = "{\"type\":\"identity.rotate\",\"seq\":1,\"prev\":\"" + std::string(h0) + "\",\"signing\":\"" + pub_of(b.sign) +
                     "\",\"encryption\":\"" + b64(b.enc_pk, 32) + "\",\"roll\":\"" + pub_of(a.roll) + "\",\"next\":\"" + commit_of(b.roll) +
                     "\",\"ts\":1760000001000}";
    if (head_hash1) {
        char h1[65];
        pp_sha256_hex(r1.data(), r1.size(), h1);
        *head_hash1 = h1;
    }
    return "{\"record\":" + r0 + ",\"sig\":\"" + sig_of(a.sign, r0) + "\"}\n" + "{\"record\":" + r1 + ",\"sig\":\"" + sig_of(b.sign, r1) +
           "\",\"sig_roll\":\"" + sig_of(a.roll, r1) + "\",\"sig_prev\":\"" + sig_of(a.sign, r1) + "\"}\n";
}

static void test_chains(void)
{
    std::string hh;
    std::string c = chain_two(&hh);
    pp_chain_head h;
    char err[200];
    CHECK(pp_chain_verify(c.data(), c.size(), NULL, &h, err, sizeof err) == 0);
    Keys a, b;
    keys_from(1, a);
    keys_from(2, b);
    unsigned char apub[32], bpub[32], commit[32];
    pp_ed25519_public(a.sign, apub);
    pp_ed25519_public(b.sign, bpub);
    pp_ed25519_public(a.roll, commit);
    pp_sha256(commit, 32, commit);
    char id[PP_ID_LEN + 1];
    pp_user_id(apub, commit, id);
    CHECK(strcmp(h.id, id) == 0 && h.seq == 1 && memcmp(h.sign_pub, bpub, 32) == 0 && memcmp(h.enc_pub, b.enc_pk, 32) == 0);
    CHECK(hh == h.head_hash);
    CHECK(pp_chain_verify(c.data(), c.size(), id, &h, err, sizeof err) == 0);
    CHECK(pp_chain_verify(c.data(), c.size(), "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", &h, err, sizeof err) != 0);
    /* the first record alone is a chain too */
    std::string first = c.substr(0, c.find('\n') + 1);
    CHECK(pp_chain_verify(first.data(), first.size(), id, &h, err, sizeof err) == 0 && h.seq == 0);
    /* any byte changed breaks it */
    std::string bad = c;
    bad[c.find("1760000001000")] = '2';
    CHECK(pp_chain_verify(bad.data(), bad.size(), NULL, &h, err, sizeof err) != 0);
    /* a rotation without the roll key's signature */
    bad = c;
    size_t at = bad.find("\"sig_roll\":\"") + 12;
    bad[at] = bad[at] == 'A' ? 'B' : 'A';
    CHECK(pp_chain_verify(bad.data(), bad.size(), NULL, &h, err, sizeof err) != 0);
}

/* ------------------------------------------------------------------ Levee: ids and custody receipts (spec/06) */

static const unsigned char kLeveeSeed[32] = { 'l', 'e', 'v', 'e', 'e', ' ', 's', 'e', 'e', 'd', ' ', 'f', 'o', 'r', ' ', 't',
                                              'h', 'e', ' ', 'v', 'e', 'c', 't', 'o', 'r', 's', ' ', '.', '.', '.', '.', '.' };

static void test_levee(void)
{
    unsigned char pub[32], sk[32], pk[32];
    char id[PP_ID_LEN + 1];
    CHECK(pp_ed25519_public(kLeveeSeed, pub) == 0);
    pp_key_id_b32(PP_LABEL_LEVEE, pub, id);
    CHECK(pp_seal_key_from_seed(kLeveeSeed, PP_SEAL_INFO_LEVEE, sk, pk) == 0);
    pp_signer s;
    pp_signer_from_seed(&s, id, kLeveeSeed);

    const char *puddle = "xbaaqzgzryy6hzq2czq6vyirhtinnk7tmkidavruesfno5sj6awa", *nonce = "AAECAwQFBgcICQoLDA0ODw==";
    char h[65], hdr[PP_CUSTODY_MAX], other[65];
    pp_sha256_hex("sealed body", 11, h);
    pp_sha256_hex("another body", 12, other);
    CHECK(pp_custody_sign(&s, puddle, nonce, h, hdr, sizeof hdr) == 0);
    CHECK(pp_custody_verify(hdr, puddle, id, pub, nonce, h) == PP_RECEIPT_OK);
    CHECK(pp_custody_verify(hdr, puddle, id, pub, nonce, other) == PP_RECEIPT_BAD);
    CHECK(pp_custody_verify(hdr, puddle, id, pub, "AAECAwQFBgcICQoLDA0ODg==", h) == PP_RECEIPT_BAD);
    CHECK(pp_custody_verify(hdr, "6qxmili24eyrwz3ovjjtml6zbxehkxwrhl2dm4ypu3p7pzecrtcq", id, pub, nonce, h) == PP_RECEIPT_WRONG_KEY);
    CHECK(pp_custody_verify("", puddle, id, pub, nonce, h) == PP_RECEIPT_MISSING);
    unsigned char wrong[32];
    memcpy(wrong, pub, 32);
    wrong[0] ^= 1;
    CHECK(pp_custody_verify(hdr, puddle, id, wrong, nonce, h) == PP_RECEIPT_WRONG_KEY);

    /* giving up: the custody text under another label, so neither signature passes for the other */
    char und[100];
    CHECK(pp_undelivered_sign(&s, puddle, nonce, h, und, sizeof und) == 0);
    const char *custody_sig = strstr(hdr, "sig=") + 4;
    CHECK(pp_undelivered_verify(und, puddle, id, pub, nonce, h) == PP_RECEIPT_OK);
    CHECK(pp_undelivered_verify(custody_sig, puddle, id, pub, nonce, h) == PP_RECEIPT_BAD);
    CHECK(strcmp(und, custody_sig) != 0);
    CHECK(pp_undelivered_verify(und, puddle, id, pub, nonce, other) == PP_RECEIPT_BAD);
    CHECK(pp_undelivered_verify(und, puddle, id, pub, "AAECAwQFBgcICQoLDA0ODg==", h) == PP_RECEIPT_BAD);
    CHECK(pp_undelivered_verify(und, "6qxmili24eyrwz3ovjjtml6zbxehkxwrhl2dm4ypu3p7pzecrtcq", id, pub, nonce, h) == PP_RECEIPT_BAD);
    CHECK(pp_undelivered_verify(und, puddle, id, wrong, nonce, h) == PP_RECEIPT_WRONG_KEY);
    CHECK(pp_undelivered_verify("", puddle, id, pub, nonce, h) == PP_RECEIPT_MISSING);
    CHECK(pp_undelivered_verify("bm90IGEgc2lnbmF0dXJl", puddle, id, pub, nonce, h) == PP_RECEIPT_BAD);

    /* the vectors: what another implementation must make from the same seed */
    std::string j = slurp(vectors_dir + "/levee.json");
    const char *w = getenv("PP_WRITE_VECTORS");
    if (w && *w) {
        std::string out = "{\n  \"about\": \"Levees (spec/06-levee.md): from the seed (hex), the Ed25519 public key, the Levee's id, and its sealing key "
                          "(HKDF-SHA256, no salt, info levee-seal-v1, then X25519); and custody receipts, which must check as `expect` for the "
                          "Puddle `for`, the request's `nonce` and the SHA-256 of `body`; and `undelivered`, the `sig` of one item of a notice that "
                          "the Levee gave up (POST /stream/v1/undelivered), checked the same way.\",\n";
        out += "  \"seed\": \"" + hexs(kLeveeSeed, 32) + "\",\n  \"public_key\": \"" + hexs(pub, 32) + "\",\n  \"id\": \"" + id +
               "\",\n  \"seal_public_key\": \"" + hexs(pk, 32) + "\",\n  \"custody\": [\n";
        out += "    {\"name\": \"a good custody receipt\", \"for\": \"" + std::string(puddle) + "\", \"nonce\": \"" + nonce +
               "\", \"body\": \"sealed body\", \"header\": \"" + hdr + "\", \"expect\": \"ok\"},\n";
        out += "    {\"name\": \"another body\", \"for\": \"" + std::string(puddle) + "\", \"nonce\": \"" + nonce +
               "\", \"body\": \"another body\", \"header\": \"" + hdr + "\", \"expect\": \"bad\"},\n";
        out += "    {\"name\": \"for another Puddle\", \"for\": \"6qxmili24eyrwz3ovjjtml6zbxehkxwrhl2dm4ypu3p7pzecrtcq\", \"nonce\": \"" +
               std::string(nonce) + "\", \"body\": \"sealed body\", \"header\": \"" + hdr + "\", \"expect\": \"wrong_key\"},\n";
        out += "    {\"name\": \"none\", \"for\": \"" + std::string(puddle) + "\", \"nonce\": \"" + nonce +
               "\", \"body\": \"sealed body\", \"header\": \"\", \"expect\": \"missing\"}\n  ],\n  \"undelivered\": [\n";
        auto item = [&](const char *name, const char *for_id, const char *body, const char *sig, const char *expect) {
            return "    {\"name\": \"" + std::string(name) + "\", \"for\": \"" + for_id + "\", \"nonce\": \"" + nonce + "\", \"body\": \"" +
                   body + "\", \"sig\": \"" + sig + "\", \"expect\": \"" + expect + "\"}";
        };
        out += item("a good notice", puddle, "sealed body", und, "ok") + ",\n";
        out += item("another body", puddle, "another body", und, "bad") + ",\n";
        out += item("for another Puddle", "6qxmili24eyrwz3ovjjtml6zbxehkxwrhl2dm4ypu3p7pzecrtcq", "sealed body", und, "bad") + ",\n";
        out += item("the custody receipt's signature", puddle, "sealed body", custody_sig, "bad") + ",\n";
        out += item("none", puddle, "sealed body", "", "missing") + "\n  ]\n}\n";
        FILE *f = fopen((std::string(w) + "/levee.json").c_str(), "wb");
        CHECK(f != NULL);
        if (f) {
            fwrite(out.data(), 1, out.size(), f);
            fclose(f);
        }
        j = out;
    }
    CHECK(!j.empty());
    const char *t = j.c_str();
    size_t n = j.size();
    CHECK(str(t, n, "public_key") == hexs(pub, 32) && str(t, n, "id") == id && str(t, n, "seal_public_key") == hexs(pk, 32));
    int count = 0;
    for (pp_span it : items(t, n, "custody")) {
        std::string body = str(it.p, it.len, "body"), expect = str(it.p, it.len, "expect");
        char bh[65];
        pp_sha256_hex(body.data(), body.size(), bh);
        pp_receipt_check c = pp_custody_verify(str(it.p, it.len, "header").c_str(), str(it.p, it.len, "for").c_str(), id, pub,
                                               str(it.p, it.len, "nonce").c_str(), bh);
        const char *got = c == PP_RECEIPT_OK ? "ok" : c == PP_RECEIPT_MISSING ? "missing" : c == PP_RECEIPT_WRONG_KEY ? "wrong_key" : "bad";
        CHECK(expect == got);
        count++;
    }
    CHECK(count == 4);
    count = 0;
    for (pp_span it : items(t, n, "undelivered")) {
        std::string body = str(it.p, it.len, "body"), expect = str(it.p, it.len, "expect");
        char bh[65];
        pp_sha256_hex(body.data(), body.size(), bh);
        pp_receipt_check c = pp_undelivered_verify(str(it.p, it.len, "sig").c_str(), str(it.p, it.len, "for").c_str(), id, pub,
                                                   str(it.p, it.len, "nonce").c_str(), bh);
        const char *got = c == PP_RECEIPT_OK ? "ok" : c == PP_RECEIPT_MISSING ? "missing" : c == PP_RECEIPT_WRONG_KEY ? "wrong_key" : "bad";
        CHECK(expect == got);
        count++;
    }
    CHECK(count == 5);
}

/* ------------------------------------------------------------------ round trips */

static void test_sealed_request(void)
{
    static const unsigned char alice_seed[32] = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                                                   17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 32 };
    unsigned char apub[32], bsk[32], bpk[32];
    char alice[PP_ID_LEN + 1];
    pp_ed25519_public(alice_seed, apub);
    pp_key_id_b32(PP_LABEL_POND, apub, alice);
    CHECK(pp_x25519_derive("bob's sealing key, thirty-two by", 32, bsk, bpk) == 0);
    const char *bob = "6qxmili24eyrwz3ovjjtml6zbxehkxwrhl2dm4ypu3p7pzecrtcq";
    pp_signer s;
    pp_signer_from_seed(&s, alice, alice_seed);
    pp_sealed_request r;
    const char *body = "{\"hello\":\"bob\"}";
    CHECK(pp_seal_request(&s, "POST", "/stream/v1/events", body, strlen(body), bob, bpk, 0, &r) == 0);

    struct L { const unsigned char *pub; } l = { apub };
    auto lookup = [](void *u, const char *, const char *, unsigned char out[32]) -> int {
        memcpy(out, ((L *)u)->pub, 32);
        return 1;
    };
    pp_replay *rp = pp_replay_new(0);
    pp_reqsig sig;
    CHECK(pp_reqsig_authenticate(r.signature, "POST", "/stream/v1/events", r.body, r.body_len, bob, lookup, &l, rp, 0, &sig) == PP_AUTHN_OK);
    CHECK(pp_reqsig_authenticate(r.signature, "POST", "/stream/v1/events", r.body, r.body_len, bob, lookup, &l, rp, 0, NULL) ==
          PP_AUTHN_REPLAYED);
    CHECK(pp_reqsig_authenticate(r.signature, "POST", "/stream/v1/event", r.body, r.body_len, bob, lookup, &l, NULL, 0, NULL) ==
          PP_AUTHN_REJECT);
    unsigned char plain[64], key[32];
    CHECK(pp_open_request(r.seal, bsk, alice, bob, sig.nonce, "POST", "/stream/v1/events", r.body, r.body_len, plain, key) == 0);
    CHECK(memcmp(plain, body, strlen(body)) == 0 && memcmp(key, r.answer_key, 32) == 0);
    CHECK(pp_open_request(r.seal, bsk, alice, bob, sig.nonce, "POST", "/stream/v1/other", r.body, r.body_len, plain, key) != 0);

    /* the answer, and its receipt */
    std::string ans = "{\"ok\":true}";
    std::vector<unsigned char> sealed(pp_seal_answer_len(ans.size())), back(ans.size() + 1);
    size_t bl = 0;
    CHECK(pp_seal_answer(key, 200, ans.data(), ans.size(), sealed.data()) == 0);
    CHECK(pp_open_answer(r.answer_key, 200, sealed.data(), sealed.size(), back.data(), &bl) == 0 && bl == ans.size());
    CHECK(pp_open_answer(r.answer_key, 404, sealed.data(), sealed.size(), back.data(), &bl) != 0);

    pp_replay_free(rp);
    pp_sealed_request_free(&r);
}

static void test_pieces(void)
{
    unsigned char key[32];
    for (int i = 0; i < 32; i++)
        key[i] = (unsigned char)(200 - i);
    for (size_t len : { (size_t)0, (size_t)5, (size_t)PP_SEAL_RECORD, (size_t)(1 << 20) - 7 }) {
        std::vector<unsigned char> pt(len), ct(pp_seal_answer_len(len)), back(len + 1);
        for (size_t i = 0; i < len; i++)
            pt[i] = (unsigned char)(i * 31);
        size_t bl = 0;
        CHECK(pp_seal_piece(key, 3, 0, pt.data(), len, ct.data()) == 0);
        CHECK(pp_open_piece(key, 3, 0, ct.data(), ct.size(), back.data(), &bl) == 0 && bl == len && memcmp(back.data(), pt.data(), len) == 0);
        CHECK(pp_open_piece(key, 4, 0, ct.data(), ct.size(), back.data(), &bl) != 0);
        CHECK(pp_open_piece(key, PP_PIECE_HASHES, 0, ct.data(), ct.size(), back.data(), &bl) != 0);
        if (ct.size() > 16 + PP_SEAL_TAG_LEN)
            CHECK(pp_open_piece(key, 3, 0, ct.data(), ct.size() - 1, back.data(), &bl) != 0);
    }
}

/* ------------------------------------------------------------------ keeping history */

static void fill(unsigned char *b, size_t n, unsigned char start)
{
    for (size_t i = 0; i < n; i++)
        b[i] = (unsigned char)(start + i);
}

/* the copy at a Levee: its key, and what an object is named (libs/vectors/copy.json) */
static void test_copy(void)
{
    const std::string j = slurp(vectors_dir + "/copy.json");
    CHECK(!j.empty());
    unsigned char sk[32], key[32], want[32];
    CHECK(pp_hex_decode(str(j.data(), j.size(), "encryption_private_key").c_str(), sk, 32) == 0 && pp_hex_decode(str(j.data(), j.size(), "copy_key").c_str(), want, 32) == 0);
    CHECK(pp_copy_key(sk, key) == 0 && !memcmp(key, want, 32));
    const std::string plain = str(j.data(), j.size(), "plain"), body = str(j.data(), j.size(), "body"), target = str(j.data(), j.size(), "target");
    char name[PP_COPY_NAME_LEN + 1];
    CHECK(pp_copy_name(key, str(j.data(), j.size(), "kind")[0], target.c_str(), body.c_str(), plain.data(), plain.size(), name) == 0 &&
          str(j.data(), j.size(), "name") == name);
}

static void test_history(void)
{
    /* fixed inputs, so another implementation can make the same bytes */
    unsigned char hk[32], salt[32], nonce1[12], nonce2[12], kw[32], wnonce[12], usalt[16], sk_r[32], pk_r[32], sk_e[32];
    fill(hk, 32, 0x10);
    fill(salt, 32, 0x40);
    fill(nonce1, 12, 0x70);
    fill(nonce2, 12, 0x80);
    fill(kw, 32, 0x90);
    fill(wnonce, 12, 0xb0);
    fill(usalt, 16, 0xc0);
    fill(sk_r, 32, 0x01);
    fill(sk_e, 32, 0x21);
    CHECK(pp_x25519_public(sk_r, pk_r) == 0);

    char kid[PP_HISTORY_KID_LEN + 1], tag_dm[PP_ID_LEN + 1], tag_group[PP_ID_LEN + 1];
    CHECK(pp_history_kid(hk, kid) == 0 && strlen(kid) == PP_HISTORY_KID_LEN);
    const char *dm = "ldhq3r6x5ycw2wv7mny4bscxk3yb6qxhm2uqp7hz4zqhf2fyd2ka", *group = "ff6mqrg3vyp2xshcxvu4wyl3j2ws3wnajkvpa3zsl3pl7ejk2fca";
    CHECK(pp_history_tag(hk, "chat", dm, tag_dm) == 0 && pp_history_tag(hk, "chat", group, tag_group) == 0 && strcmp(tag_dm, tag_group) != 0);
    char other[PP_ID_LEN + 1];
    CHECK(pp_history_tag(hk, "pond", dm, other) == 0 && strcmp(other, tag_dm) != 0); /* the kind counts */
    CHECK(pp_history_tag(hk, "Chat", dm, other) == -1 && pp_history_tag(hk, "", dm, other) == -1);

    /* a blob of two frames: one full, one short */
    unsigned char header[PP_BLOB_HEADER_LEN], key[32], back_salt[32];
    CHECK(pp_blob_header(salt, header) == 0 && pp_blob_header_parse(header, sizeof header, back_salt) == 0 && !memcmp(back_salt, salt, 32));
    CHECK(pp_blob_key(hk, salt, key) == 0);
    std::vector<unsigned char> pt1(PP_FRAME_MAX), blob(header, header + sizeof header);
    for (size_t i = 0; i < pt1.size(); i++)
        pt1[i] = (unsigned char)(i * 7);
    const char pt2[] = "one line of a log, as a frame of its own\n";
    std::vector<unsigned char> f1(pt1.size() + PP_FRAME_OVERHEAD), f2(sizeof pt2 - 1 + PP_FRAME_OVERHEAD);
    CHECK(pp_blob_seal_frame(key, nonce1, pt1.data(), pt1.size(), f1.data()) == 0);
    CHECK(pp_blob_seal_frame(key, nonce2, pt2, sizeof pt2 - 1, f2.data()) == 0);
    blob.insert(blob.end(), f1.begin(), f1.end());
    blob.insert(blob.end(), f2.begin(), f2.end());
    unsigned char digest[32];
    pp_sha256(blob.data(), blob.size(), digest);

    /* reading it back: frame by frame, a cut-off frame, a changed byte, the wrong key */
    {
        std::vector<unsigned char> out(PP_FRAME_MAX);
        size_t at = PP_BLOB_HEADER_LEN, fl = 0, ol = 0;
        CHECK(pp_blob_open_frame(key, blob.data() + at, blob.size() - at, &fl, out.data(), &ol) == 0 && ol == pt1.size() &&
              !memcmp(out.data(), pt1.data(), ol) && fl == f1.size());
        at += fl;
        CHECK(at == PP_BLOB_HEADER_LEN + (PP_FRAME_MAX + PP_FRAME_OVERHEAD)); /* where a whole blob's second frame starts */
        CHECK(pp_blob_open_frame(key, blob.data() + at, blob.size() - at, &fl, out.data(), &ol) == 0 && ol == sizeof pt2 - 1 &&
              !memcmp(out.data(), pt2, ol) && at + fl == blob.size());
        CHECK(pp_blob_open_frame(key, blob.data() + at, blob.size() - at - 1, &fl, out.data(), &ol) == 1); /* cut short */
        CHECK(pp_blob_open_frame(key, blob.data() + at, 3, &fl, out.data(), &ol) == 1);
        std::vector<unsigned char> bad(blob);
        bad[at + 20] ^= 1;
        CHECK(pp_blob_open_frame(key, bad.data() + at, bad.size() - at, &fl, out.data(), &ol) == -1);
        unsigned char wrong[32];
        memcpy(wrong, key, 32);
        wrong[0] ^= 1;
        CHECK(pp_blob_open_frame(wrong, blob.data() + at, blob.size() - at, &fl, out.data(), &ol) == -1);
        unsigned char huge[4] = { 0x7f, 0, 0, 0 };
        CHECK(pp_blob_open_frame(key, huge, 4, &fl, out.data(), &ol) == -1); /* longer than a frame can be */
        unsigned char nothing[PP_FRAME_OVERHEAD];
        CHECK(pp_blob_seal_frame(key, NULL, "", 0, nothing) == 0 &&
              pp_blob_open_frame(key, nothing, sizeof nothing, &fl, out.data(), &ol) == 0 && ol == 0); /* an empty frame */
        std::vector<unsigned char> big(PP_FRAME_MAX + 1 + PP_FRAME_OVERHEAD);
        CHECK(pp_blob_seal_frame(key, NULL, big.data(), PP_FRAME_MAX + 1, big.data()) == -1);
        unsigned char hdr2[PP_BLOB_HEADER_LEN];
        memcpy(hdr2, header, sizeof hdr2);
        hdr2[4] = 2;
        CHECK(pp_blob_header_parse(hdr2, sizeof hdr2, back_salt) == -1 && pp_blob_header_parse(header, 39, back_salt) == -1);
    }

    /* wrapping: under a key a way of unlocking gives, and sealed to the identity */
    unsigned char wrapped[PP_WRAP_LEN], got[32], enc[32], sealed[48];
    CHECK(pp_wrap_history_key(kw, "passphrase", hk, wnonce, wrapped) == 0);
    CHECK(pp_unwrap_history_key(kw, "passphrase", kid, wrapped, got) == 0 && !memcmp(got, hk, 32));
    CHECK(pp_unwrap_history_key(kw, "keychain", kid, wrapped, got) == -1); /* the kind counts */
    CHECK(pp_unwrap_history_key(kw, "passphrase", "00000000000000000000000000000000", wrapped, got) == -1);
    {
        unsigned char wrong[32];
        memcpy(wrong, kw, 32);
        wrong[31] ^= 1;
        CHECK(pp_unwrap_history_key(wrong, "passphrase", kid, wrapped, got) == -1);
    }
    CHECK(pp_seal_history_key(pk_r, hk, sk_e, enc, sealed) == 0);
    CHECK(pp_open_history_key(enc, sk_r, kid, sealed, got) == 0 && !memcmp(got, hk, 32));
    CHECK(pp_open_history_key(enc, sk_e, kid, sealed, got) == -1);
    {
        unsigned char enc2[32], sealed2[48];
        CHECK(pp_seal_history_key(pk_r, hk, NULL, enc2, sealed2) == 0 && memcmp(enc2, enc, 32) != 0 &&
              pp_open_history_key(enc2, sk_r, kid, sealed2, got) == 0 && !memcmp(got, hk, 32));
    }

    /* the keys the ways of unlocking give (a small scrypt cost here; a real one is log2_n 17) */
    unsigned char pkw[32], skw[32], again[32];
    const char *pass = "correct horse battery staple", *secret = "a container secret of some length";
    CHECK(pp_passphrase_key(pass, strlen(pass), usalt, 10, 8, 1, pkw) == 0);
    CHECK(pp_passphrase_key(pass, strlen(pass), usalt, 10, 8, 1, again) == 0 && !memcmp(again, pkw, 32));
    CHECK(pp_passphrase_key("Correct horse battery staple", strlen(pass), usalt, 10, 8, 1, again) == 0 && memcmp(again, pkw, 32) != 0);
    CHECK(pp_passphrase_key(pass, strlen(pass), usalt, 9, 8, 1, again) == -1);
    CHECK(pp_secret_key(secret, strlen(secret), usalt, skw) == 0 && pp_secret_key("too short", 9, usalt, again) == -1);
    unsigned char fresh[32], fresh2[32];
    CHECK(pp_history_key_new(fresh) == 0 && pp_history_key_new(fresh2) == 0 && memcmp(fresh, fresh2, 32) != 0);

    /* the vectors */
    std::string j = slurp(vectors_dir + "/history.json");
    const char *w = getenv("PP_WRITE_VECTORS");
    if (w && *w) {
        std::string out = "{\n  \"about\": \"Keeping history at rest (the wiki's protocol/storage): from `history_key`, its `kid` and the "
                          "`tags` of two chats; an encrypted blob made of `blob_salt` and two frames with the nonces given (the first "
                          "PP_FRAME_MAX bytes of i*7 mod 256, the second `frame2_plain`), given as its SHA-256 and its first frame's last "
                          "48 bytes; the history key `wrapped` under `wrap_key` as `wrap_kind`; `sealed` to the identity key whose secret is "
                          "`identity_secret`, with the ephemeral `ephemeral_secret`; and the keys a passphrase (scrypt, the cost given) and a "
                          "container secret give with `unlock_salt`. All hex but the texts.\",\n";
        out += "  \"history_key\": \"" + hexs(hk, 32) + "\",\n  \"kid\": \"" + kid + "\",\n";
        out += "  \"tags\": [\n    {\"kind\": \"chat\", \"name\": \"" + std::string(dm) + "\", \"tag\": \"" + tag_dm + "\"},\n" +
               "    {\"kind\": \"chat\", \"name\": \"" + group + "\", \"tag\": \"" + tag_group + "\"}\n  ],\n";
        out += "  \"blob_salt\": \"" + hexs(salt, 32) + "\",\n  \"blob_key\": \"" + hexs(key, 32) + "\",\n  \"frame1_nonce\": \"" +
               hexs(nonce1, 12) + "\",\n  \"frame2_nonce\": \"" + hexs(nonce2, 12) + "\",\n  \"frame2_plain\": \"" +
               std::string(pt2, sizeof pt2 - 2) + "\\n\",\n  \"frame2\": \"" + hexs(f2.data(), f2.size()) + "\",\n  \"frame1_tail\": \"" +
               hexs(f1.data() + f1.size() - 48, 48) + "\",\n  \"blob_sha256\": \"" + hexs(digest, 32) + "\",\n";
        out += "  \"wrap_kind\": \"passphrase\",\n  \"wrap_key\": \"" + hexs(kw, 32) + "\",\n  \"wrap_nonce\": \"" + hexs(wnonce, 12) +
               "\",\n  \"wrapped\": \"" + hexs(wrapped, sizeof wrapped) + "\",\n";
        out += "  \"identity_secret\": \"" + hexs(sk_r, 32) + "\",\n  \"identity_public\": \"" + hexs(pk_r, 32) + "\",\n  \"ephemeral_secret\": \"" +
               hexs(sk_e, 32) + "\",\n  \"enc\": \"" + hexs(enc, 32) + "\",\n  \"sealed\": \"" + hexs(sealed, sizeof sealed) + "\",\n";
        out += "  \"unlock_salt\": \"" + hexs(usalt, 16) + "\",\n  \"passphrase\": \"" + pass + "\",\n  \"scrypt\": {\"log2_n\": 10, \"r\": 8, \"p\": 1},\n" +
               "  \"passphrase_key\": \"" + hexs(pkw, 32) + "\",\n  \"secret\": \"" + secret + "\",\n  \"secret_key\": \"" + hexs(skw, 32) + "\"\n}\n";
        FILE *f = fopen((std::string(w) + "/history.json").c_str(), "wb");
        CHECK(f != NULL);
        if (f) {
            fwrite(out.data(), 1, out.size(), f);
            fclose(f);
        }
        j = out;
    }
    CHECK(!j.empty());
    const char *t = j.c_str();
    size_t n = j.size();
    CHECK(str(t, n, "history_key") == hexs(hk, 32) && str(t, n, "kid") == kid);
    int tags = 0;
    for (pp_span it : items(t, n, "tags")) {
        char tg[PP_ID_LEN + 1];
        CHECK(pp_history_tag(hk, str(it.p, it.len, "kind").c_str(), str(it.p, it.len, "name").c_str(), tg) == 0 &&
              str(it.p, it.len, "tag") == tg);
        tags++;
    }
    CHECK(tags == 2);
    CHECK(str(t, n, "blob_key") == hexs(key, 32) && str(t, n, "frame2") == hexs(f2.data(), f2.size()) &&
          str(t, n, "frame1_tail") == hexs(f1.data() + f1.size() - 48, 48) && str(t, n, "blob_sha256") == hexs(digest, 32));
    CHECK(str(t, n, "frame2_plain") == pt2);
    CHECK(str(t, n, "wrapped") == hexs(wrapped, sizeof wrapped));
    CHECK(str(t, n, "identity_public") == hexs(pk_r, 32) && str(t, n, "enc") == hexs(enc, 32) && str(t, n, "sealed") == hexs(sealed, sizeof sealed));
    CHECK(str(t, n, "passphrase_key") == hexs(pkw, 32) && str(t, n, "secret_key") == hexs(skw, 32));
}

/* ------------------------------------------------------------------ unlocking from a device */

static void test_unlock(void)
{
    unsigned char idseed[32], useed[32], upub[32], esk[32], epk[32], hk[32], kw[32], sk_e[32], got[32], enc[32], ct[48], idpub[32];
    for (int i = 0; i < 32; i++) {
        idseed[i] = (unsigned char)(i + 1);
        useed[i] = (unsigned char)(i * 5 + 2);
        esk[i] = (unsigned char)(i * 3 + 7);
        hk[i] = (unsigned char)(i * 11 + 3);
        kw[i] = (unsigned char)(i * 13 + 4);
        sk_e[i] = (unsigned char)(i * 17 + 9);
    }
    char id[PP_ID_LEN + 1], kid[PP_HISTORY_KID_LEN + 1], cert[PP_UNLOCK_SIG_LEN + 1], offer[PP_UNLOCK_SIG_LEN + 1];
    CHECK(pp_ed25519_public(idseed, idpub) == 0 && pp_ed25519_public(useed, upub) == 0 && pp_x25519_public(esk, epk) == 0);
    pp_key_id_b32("", idpub, id);
    CHECK(pp_history_kid(hk, kid) == 0);
    pp_signer s;
    pp_signer_from_seed(&s, id, idseed);
    CHECK(pp_unlock_cert_sign(&s, upub, cert) == 0 && strlen(cert) == PP_UNLOCK_SIG_LEN);
    CHECK(pp_unlock_cert_verify(id, idpub, upub, cert) == 1);
    CHECK(pp_unlock_cert_verify(id, upub, upub, cert) == 0 && pp_unlock_cert_verify(id, idpub, epk, cert) == 0);
    CHECK(pp_unlock_cert_verify("nobody", idpub, upub, cert) == 0 && pp_unlock_cert_verify(id, idpub, upub, "") == 0 &&
          pp_unlock_cert_verify(id, idpub, upub, NULL) == 0);
    CHECK(pp_unlock_offer_sign(useed, id, kid, epk, offer) == 0 && pp_unlock_offer_verify(upub, id, kid, epk, offer) == 1);
    CHECK(pp_unlock_offer_verify(upub, id, kid, upub, offer) == 0 && pp_unlock_offer_verify(idpub, id, kid, epk, offer) == 0);
    CHECK(pp_unlock_offer_verify(upub, id, "00000000000000000000000000000000", epk, offer) == 0);
    CHECK(pp_unlock_offer_verify(upub, id, kid, epk, cert) == 0); /* one label is not the other */
    CHECK(pp_unlock_seal(epk, kid, "device", kw, sk_e, enc, ct) == 0);
    CHECK(pp_unlock_open(esk, kid, "device", enc, ct, got) == 0 && !memcmp(got, kw, 32));
    CHECK(pp_unlock_open(esk, kid, "passphrase", enc, ct, got) == -1);                         /* the kind counts */
    CHECK(pp_unlock_open(esk, "00000000000000000000000000000000", "device", enc, ct, got) == -1); /* and the kid */
    CHECK(pp_unlock_open(sk_e, kid, "device", enc, ct, got) == -1);                            /* another start's key */
    unsigned char enc2[32], ct2[48];
    CHECK(pp_unlock_seal(epk, kid, "device", kw, NULL, enc2, ct2) == 0 && memcmp(enc, enc2, 32) != 0 &&
          pp_unlock_open(esk, kid, "device", enc2, ct2, got) == 0 && !memcmp(got, kw, 32));
    ct2[0] ^= 1;
    CHECK(pp_unlock_open(esk, kid, "device", enc2, ct2, got) == -1);

    std::string j = slurp(vectors_dir + "/unlock.json");
    const char *w = getenv("PP_WRITE_VECTORS");
    if (w && *w) {
        j = "{\n  \"about\": \"Unlocking from a device (the wiki's protocol/unlock): the certificate of `unlock_public` by the identity `id`; "
            "the offer of `offer_public`; and `wrapping_key` sealed to it as `kind` with `ephemeral_secret`. All hex but the texts; "
            "`certificate` and `offer` are base64.\",\n";
        auto add = [&](const char *k, const std::string &v, bool last = false) { j += std::string("  \"") + k + "\": \"" + v + (last ? "\"\n}\n" : "\",\n"); };
        add("id", id); add("identity_seed", hexs(idseed, 32)); add("identity_public", hexs(idpub, 32)); add("unlock_seed", hexs(useed, 32));
        add("unlock_public", hexs(upub, 32)); add("certificate", cert); add("kid", kid); add("offer_secret", hexs(esk, 32));
        add("offer_public", hexs(epk, 32)); add("offer", offer); add("kind", "device"); add("wrapping_key", hexs(kw, 32));
        add("ephemeral_secret", hexs(sk_e, 32)); add("enc", hexs(enc, 32)); add("sealed", hexs(ct, 48), true);
        FILE *f = fopen((std::string(w) + "/unlock.json").c_str(), "wb");
        CHECK(f != NULL);
        if (f) {
            fwrite(j.data(), 1, j.size(), f);
            fclose(f);
        }
    }
    CHECK(!j.empty());
    const char *t = j.c_str();
    size_t n = j.size();
    CHECK(str(t, n, "id") == id && str(t, n, "identity_public") == hexs(idpub, 32) && str(t, n, "unlock_public") == hexs(upub, 32));
    CHECK(str(t, n, "certificate") == cert && str(t, n, "offer") == offer && str(t, n, "kid") == kid);
    CHECK(str(t, n, "enc") == hexs(enc, 32) && str(t, n, "sealed") == hexs(ct, 48));
}

/* ------------------------------------------------------------------ a Pond's key chain */

static void test_pond_chain(void)
{
    unsigned char k1[32], k2[32], k3[32], b1[32], b2[32], b3[32], other[32], bp1[32], bp2[32], bp3[32], pub[32];
    fill(k1, 32, 1), fill(k2, 32, 41), fill(k3, 32, 81), fill(b1, 32, 121), fill(b2, 32, 161), fill(b3, 32, 201), fill(other, 32, 7);
    CHECK(pp_ed25519_public(b1, bp1) == 0 && pp_ed25519_public(b2, bp2) == 0 && pp_ed25519_public(b3, bp3) == 0);
    char line[PP_POND_RECORD_MAX], id[PP_ID_LEN + 1], err[200], kid[65];
    size_t n = pp_pond_chain_start(k1, bp1, line, sizeof line);
    CHECK(n > 0);
    std::string one(line, n);
    pp_ed25519_public(k1, pub);
    pp_key_id_b32(PP_LABEL_POND, pub, id);
    pp_pond_head h;
    CHECK(pp_pond_chain_verify(one.data(), one.size(), id, &h, err, sizeof err) == 0 && h.seq == 0 && !memcmp(h.sign_pub, pub, 32) && !strcmp(h.id, id));

    /* replaced twice: the id stays, the keys are the new ones */
    n = pp_pond_chain_next(one.data(), one.size(), k1, k2, b1, bp2, line, sizeof line);
    CHECK(n > 0);
    std::string two = one + std::string(line, n);
    n = pp_pond_chain_next(two.data(), two.size(), k2, k3, b2, bp3, line, sizeof line);
    CHECK(n > 0);
    std::string three = two + std::string(line, n);
    unsigned char sk[32], seal[32], seal1[32];
    pp_ed25519_public(k3, pub);
    CHECK(pp_seal_key_from_seed(k3, PP_SEAL_INFO_POND, sk, seal) == 0 && pp_seal_key_from_seed(k1, PP_SEAL_INFO_POND, sk, seal1) == 0);
    CHECK(pp_pond_chain_verify(three.data(), three.size(), id, &h, err, sizeof err) == 0 && h.seq == 2 && !strcmp(h.id, id) &&
          !memcmp(h.sign_pub, pub, 32) && !memcmp(h.seal_pub, seal, 32));
    CHECK(pp_pond_chain_extends(one.data(), one.size(), three.data(), three.size()));
    CHECK(pp_pond_chain_extends(three.data(), three.size(), three.data(), three.size()));
    CHECK(!pp_pond_chain_extends(three.data(), three.size(), two.data(), two.size()));
    pp_key_id(seal1, kid);
    CHECK(pp_pond_chain_seal_kid(three.data(), three.size(), kid));
    pp_key_id(pub, kid);
    CHECK(!pp_pond_chain_seal_kid(three.data(), three.size(), kid));

    /* a thief with the key but not the backup key; the key that was replaced; a backup key already used */
    CHECK(pp_pond_chain_next(one.data(), one.size(), k1, other, other, bp2, line, sizeof line) == 0);
    CHECK(pp_pond_chain_next(two.data(), two.size(), k1, other, b2, bp3, line, sizeof line) == 0);
    CHECK(pp_pond_chain_next(two.data(), two.size(), k2, other, b1, bp3, line, sizeof line) == 0);
    /* another end to the same start is valid by itself, and is not an extension of what is held */
    n = pp_pond_chain_next(one.data(), one.size(), k1, other, b1, bp3, line, sizeof line);
    std::string fork = one + std::string(line, n);
    CHECK(n > 0 && pp_pond_chain_verify(fork.data(), fork.size(), id, &h, err, sizeof err) == 0);
    CHECK(!pp_pond_chain_extends(two.data(), two.size(), fork.data(), fork.size()));

    /* broken ones: every byte of the last record and its signatures counts, as does the order, the Pond, and the end */
    auto good = [&](const std::string &c) { return pp_pond_chain_verify(c.data(), c.size(), id, &h, err, sizeof err) == 0; };
    for (const char *what : {"\"seq\":1", "\"prev\":\"", "\"signing\":\"", "\"sealing\":\"", "\"backup\":\"", "\"backup_key\":\"", "\"sig\":\"", "\"sig_prev\":\"", "\"sig_backup\":\""}) {
        std::string bad = two;
        size_t at = bad.find(what, one.size());
        CHECK(at != std::string::npos);
        at += strlen(what) - (what[strlen(what) - 1] == '"' ? 0 : 1);
        bad[at] = bad[at] == '2' ? '3' : '2';
        CHECK(!good(bad));
    }
    CHECK(!good("") && !good(two.substr(0, two.size() - 1)) && !good(two.substr(one.size())) && !good(two + "\n") && !good(one + one));
    CHECK(pp_pond_chain_verify(two.data(), two.size(), "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", &h, err, sizeof err) != 0);

    const char *w = getenv("PP_WRITE_VECTORS");
    if (w) {
        std::string out = "{\n  \"seeds\": [\"" + hexs(k1, 32) + "\", \"" + hexs(k2, 32) + "\", \"" + hexs(k3, 32) + "\"],\n  \"backup_seeds\": [\"" +
                          hexs(b1, 32) + "\", \"" + hexs(b2, 32) + "\", \"" + hexs(b3, 32) + "\"],\n  \"id\": \"" + id + "\",\n  \"lines\": [";
        for (size_t at = 0; at < three.size();) {
            size_t nl = three.find('\n', at);
            out += at ? ",\n    \"" : "\n    \"";
            for (char c : three.substr(at, nl - at))
                out += c == '"' ? std::string("\\\"") : std::string(1, c);
            out += "\"";
            at = nl + 1;
        }
        out += "\n  ]\n}\n";
        FILE *f = fopen((std::string(w) + "/pond_keys.json").c_str(), "wb");
        CHECK(f && fwrite(out.data(), 1, out.size(), f) == out.size());
        if (f)
            fclose(f);
        return;
    }
    std::string v = slurp(vectors_dir + "/pond_keys.json"), text;
    CHECK(str(v.data(), v.size(), "id") == id);
    for (const pp_span &l : items(v.data(), v.size(), "lines")) {
        std::string s(l.len + 1, '\0');
        CHECK(pp_json_string(l, &s[0], s.size()) == 0);
        text += std::string(s.c_str()) + "\n";
    }
    CHECK(text == three);
}

/* joining with a passphrase (spec/15): RFC 9382's own vectors for SPAKE2-P256-SHA256-HKDF-HMAC, then our use of it */
static void test_pake(void)
{
    struct V {
        const char *a, *b, *w, *x, *y, *pa, *pb, *ke, *ca, *cb;
    };
    static const V rfc[] = {
    { "server", "client", "2ee57912099d31560b3a44b1184b9b4866e904c49d12ac5042c97dca461b1a5f", "43dd0fd7215bdcb482879fca3220c6a968e66d70b1356cac18bb26c84a78d729", "dcb60106f276b02606d8ef0a328c02e4b629f84f89786af5befb0bc75b6e66be",
      "04a56fa807caaa53a4d28dbb9853b9815c61a411118a6fe516a8798434751470f9010153ac33d0d5f2047ffdb1a3e42c9b4e6be662766e1eeb4116988ede5f912c",
      "0406557e482bd03097ad0cbaa5df82115460d951e3451962f1eaf4367a420676d09857ccbc522686c83d1852abfa8ed6e4a1155cf8f1543ceca528afb591a1e0b7",
      "0e0672dc86f8e45565d338b0540abe69",
      "58ad4aa88e0b60d5061eb6b5dd93e80d9c4f00d127c65b3b35b1b5281fee38f0",
      "d3e2e547f1ae04f2dbdbf0fc4b79f8ecff2dff314b5d32fe9fcef2fb26dc459b" },
    { "", "client", "0548d8729f730589e579b0475a582c1608138ddf7054b73b5381c7e883e2efae", "403abbe3b1b4b9ba17e3032849759d723939a27a27b9d921c500edde18ed654b", "903023b6598908936ea7c929bd761af6039577a9c3f9581064187c3049d87065",
      "04a897b769e681c62ac1c2357319a3d363f610839c4477720d24cbe32f5fd85f44fb92ba966578c1b712be6962498834078262caa5b441ecfa9d4a9485720e918a",
      "04e0f816fd1c35e22065d5556215c097e799390d16661c386e0ecc84593974a61b881a8c82327687d0501862970c64565560cb5671f696048050ca66ca5f8cc7fc",
      "642f05c473c2cd79909f9a841e2f30a7",
      "47d29e6666af1b7dd450d571233085d7a9866e4d49d2645e2df975489521232b",
      "3313c5cefc361d27fb16847a91c2a73b766ffa90a4839122a9b70a2f6bd1d6df" },
    { "server", "", "626e0cdc7b14c9db3e52a0b1b3a768c98e37852d5db30febe0497b14eae8c254", "07adb3db6bc623d3399726bfdbfd3d15a58ea776ab8a308b00392621291f9633", "b6a4fc8dbb629d4ba51d6f91ed1532cf87adec98f25dd153a75accafafedec16",
      "04f88fb71c99bfffaea370966b7eb99cd4be0ff1a7d335caac4211c4afd855e2e15a873b298503ad8ba1d9cbb9a392d2ba309b48bfd7879aefd0f2cea6009763b0",
      "040c269d6be017dccb15182ac6bfcd9e2a14de019dd587eaf4bdfd353f031101e7cca177f8eb362a6e83e7d5e729c0732e1b528879c086f39ba0f31a9661bd34db",
      "005184ff460da2ce59062c87733c299c",
      "bc9f9bbe99f26d0b2260e6456e05a86196a3307ec6663a18bf6ac825736533b2",
      "c2370e1bf813b086dff0d834e74425a06e6390f48f5411900276dcccc5a297ec" },
    { "", "", "7bf46c454b4c1b25799527d896508afd5fc62ef4ec59db1efb49113063d70cca", "8cef65df64bb2d0f83540c53632de911b5b24b3eab6cc74a97609fd659e95473", "d7a66f64074a84652d8d623a92e20c9675c61cb5b4f6a0063e4648a2fdc02d53",
      "04a65b367a3f613cf9f0654b1b28a1e3a8a40387956c8ba6063e8658563890f46ca1ef6a676598889fc28de2950ab8120b79a5ef1ea4c9f44bc98f585634b46d66",
      "04589f13218822710d98d8b2123a079041052d9941b9cf88c6617ddb2fcc0494662eea8ba6b64692dc318250030c6af045cb738bc81ba35b043c3dcb46adf6f58d",
      "fc6374762ba5cf11f4b2caa08b2cd1b9",
      "dfb4db8d48ae5a675963ea5e6c19d98d4ea028d8e898dad96ea19a80ade95dca",
      "d0f0609d1613138d354f7e95f19fb556bf52d751947241e8c7118df5ef0ae175" }
    };
    auto hex = [](const char *h) {
        std::string out(strlen(h) / 2, '\0');
        CHECK(pp_hex_decode(h, (unsigned char *)&out[0], out.size()) == 0);
        return out;
    };
    auto u = [](std::string &s) { return (unsigned char *)&s[0]; };
    for (const V &v : rfc) {
        std::string w = hex(v.w), x = hex(v.x), y = hex(v.y), pa = hex(v.pa), pb = hex(v.pb), ke = hex(v.ke), ca = hex(v.ca),
                    cb = hex(v.cb);
        unsigned char share[PP_PAKE_SHARE_LEN];
        CHECK(pp_pake_share(0, u(w), u(x), share) == 0 && !memcmp(share, u(pa), sizeof share));
        CHECK(pp_pake_share(1, u(w), u(y), share) == 0 && !memcmp(share, u(pb), sizeof share));
        for (int server = 0; server < 2; server++) {
            pp_pake_keys k;
            CHECK(pp_pake_finish(server, u(w), u(server ? y : x), u(server ? pb : pa), u(server ? pa : pb), v.a, v.b, &k) == 0);
            CHECK(!memcmp(k.ke, u(ke), 16) && !memcmp(k.ca, u(ca), 32) && !memcmp(k.cb, u(cb), 32));
        }
    }

    /* a passphrase end to end: the same one agrees, another doesn't; the invite opens only with the key */
    unsigned char w[32], other[32], x[32], y[32], pa[PP_PAKE_SHARE_LEN], pb[PP_PAKE_SHARE_LEN];
    CHECK(pp_pake_password("purple ducks", w) == 0 && pp_pake_password("purple duck", other) == 0 && memcmp(w, other, 32));
    std::string v = slurp(vectors_dir + "/join.json"), want = str(v.data(), v.size(), "w");
    char got[65];
    pp_hex_encode(w, 32, got);
    CHECK(str(v.data(), v.size(), "passphrase") == "purple ducks" && want == got);
    CHECK(pp_pake_scalar(x) == 0 && pp_pake_scalar(y) == 0 && pp_pake_share(0, w, x, pa) == 0 && pp_pake_share(1, w, y, pb) == 0);
    pp_pake_keys client, server, wrong;
    CHECK(pp_pake_finish(0, w, x, pa, pb, PP_JOIN_ID_CLIENT, PP_JOIN_ID_SERVER, &client) == 0);
    CHECK(pp_pake_finish(1, w, y, pb, pa, PP_JOIN_ID_CLIENT, PP_JOIN_ID_SERVER, &server) == 0);
    CHECK(!memcmp(&client, &server, sizeof client));
    CHECK(pp_pake_finish(1, other, y, pb, pa, PP_JOIN_ID_CLIENT, PP_JOIN_ID_SERVER, &wrong) == 0 && memcmp(wrong.ca, client.ca, 32));
    pb[64] ^= 1; /* off the curve */
    CHECK(pp_pake_finish(0, w, x, pa, pb, PP_JOIN_ID_CLIENT, PP_JOIN_ID_SERVER, &wrong) != 0);
    const std::string invite = "pool://pool.example.org?pool=x";
    std::vector<unsigned char> box(invite.size() + 16), open(invite.size());
    CHECK(pp_pake_seal(server.ke, invite.data(), invite.size(), box.data()) == 0);
    CHECK(pp_pake_open(client.ke, box.data(), box.size(), open.data()) == 0 && !memcmp(open.data(), invite.data(), open.size()));
    CHECK(pp_pake_open(wrong.ke, box.data(), box.size(), open.data()) != 0 || !memcmp(wrong.ke, client.ke, 16));
    box[0] ^= 1;
    CHECK(pp_pake_open(client.ke, box.data(), box.size(), open.data()) != 0);
}

int main(int argc, char **argv)
{
    vectors_dir = argc > 1 ? argv[1] : "../vectors";
    test_rfc9180();
    test_signatures();
    test_devices();
    test_chains();
    test_levee();
    test_sealed_request();
    test_pieces();
    test_copy();
    test_history();
    test_unlock();
    test_pond_chain();
    test_pake();
    if (failures)
        fprintf(stderr, "%d failure(s)\n", failures);
    else
        printf("libpuddle-proto: all good\n");
    return failures ? 1 : 0;
}
