// The app as a phone (docs/identity.md, "Devices"): pairing with a real Puddle over TLS, the owner accepting it from the
// desktop app, then the phone's Chats using that Puddle as a thin client, signing every request and believing only
// answers the Puddle signed. And what goes wrong: a link that doesn't work, a key that isn't the Puddle's, a certificate
// that changes (nothing to approve), a phone that is removed. And calls on the phone, over a leg of its own.
#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>

#include "testnode.h"
#include "base/encoding.h"
#include "../src/gui/app/phone.h"
#include "federation/calls.h"
#include "core/keyring.h"
#include "service/locked.h"
#include "service/server.h"
#include "service/unlock.h"

#include <atomic>
#include <openssl/rand.h>

#include <mutex>
#include <QSet>
#include <QJsonArray>
#include "core/group.h"

static int failures;
#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

static QJsonObject row(JsonListModel *m, const QString &key, const QString &value)
{
    for (const QJsonObject &o : m->items())
        if (o.value(key).toString() == value)
            return o;
    return {};
}

/* what a phone holds for its Puddle: its signing key, then its sealing key (spec/09) */
static QByteArray keysOf(const QString &dataDir)
{
    char err[300];
    puddle_identity *id = puddle_identity_open(dataDir.toUtf8().constData(), err, sizeof err);
    if (!id)
        return QByteArray();
    unsigned char pub[32], enc[32];
    puddle_identity_public(id, pub, enc, nullptr);
    puddle_identity_close(id);
    return QByteArray(reinterpret_cast<const char *>(pub), 32) + QByteArray(reinterpret_cast<const char *>(enc), 32);
}

/* the `k` a pairing link carries: the sealing key, base32 */
static QString linkKeyOf(const QString &dataDir)
{
    const QByteArray k = keysOf(dataDir).mid(32);
    char out[60];
    puddle_base32_encode(reinterpret_cast<const unsigned char *>(k.constData()), 32, out, sizeof out);
    return QString::fromLatin1(out);
}

int main(int argc, char **argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QCoreApplication app(argc, argv);
    QTemporaryDir tmp;
    CHECK(tmp.isValid());

    Node alice, bob;
    CHECK(alice.up(tmp.path(), "Alice"));
    CHECK(bob.up(tmp.path(), "Bob"));
    Chats &A = *alice.chats, &B = *bob.chats;
    CHECK(until([&] { return A.connected() && B.connected(); }));
    /* Alice and Bob are friends */
    A.request(bob.link, "hi", "main");
    CHECK(until([&] { return B.incomingRequests() == 1; }));
    B.accept(alice.uid, "main");
    auto *people_a = static_cast<JsonListModel *>(A.people());
    CHECK(until([&] { return row(people_a, "id", bob.uid).value("state").toString() == "active"; }));

    /* ---- a link that is not one, or not any more ---- */
    const QString phoneDir = tmp.path() + "/phone";
    Chats P;
    P.setInterval(100);
    Phone phone(&P, phoneDir);
    phone.setPollInterval(100);
    CHECK(phone.state() == "unpaired");
    phone.pair("https://example.org", "My phone");
    CHECK(phone.state() == "unpaired" && phone.error().contains("isn't a pairing link"));
    {
        ApiClient::PairingLink l;
        const QString id = alice.uid, secret(32, QLatin1Char('a')), k = "&k=" + linkKeyOf(alice.cfg.data_dir);
        CHECK(ApiClient::parsePairingLink("puddle-pair://203.0.113.7:8443?id=" + id + k + "&secret=" + secret, &l) && l.base.toString() == "https://203.0.113.7:8443" &&
              l.sealKey == keysOf(alice.cfg.data_dir).mid(32));
        CHECK(ApiClient::parsePairingLink("puddle-pair://[2001:db8::1]?id=" + id + k + "&secret=" + secret, &l) && l.base.port() == 443);
        CHECK(!ApiClient::parsePairingLink("puddle-pair://203.0.113.7:8443?id=" + id + "&secret=" + secret, &l)); /* no key: the old kind */
        CHECK(!ApiClient::parsePairingLink("puddle-pair://203.0.113.7?id=short&secret=" + secret, &l));
        CHECK(!ApiClient::parsePairingLink("puddle-pair://203.0.113.7?id=" + id + "&secret=XYZ", &l));
        /* a well-formed link whose secret was never made: the Puddle says nothing, and the phone says the link didn't work */
        phone.pair(QString("puddle-pair://127.0.0.1:%1?id=%2&k=%3&secret=%4").arg(alice.cfg.port).arg(alice.uid, linkKeyOf(alice.cfg.data_dir), secret), "My phone");
        CHECK(until([&] { return phone.state() == "unpaired" && phone.error().contains("didn't work"); }));
    }

    /* ---- the owner makes a link on the computer; the phone pairs with it ---- */
    QSignalSpy newDevice(&A, &Chats::newDevice);
    A.startPairing();
    CHECK(until([&] { return A.pairingLink().startsWith("puddle-pair://"); }));
    CHECK(A.pairingLink().contains(alice.uid) && A.pairingExpires() > QDateTime::currentMSecsSinceEpoch());
    phone.pair(A.pairingLink(), "  My phone ");
    CHECK(until([&] { return phone.state() == "waiting"; }));
    CHECK(phone.check().size() == 6 && phone.error().isEmpty() && phone.puddleId() == alice.uid);
    CHECK(QFile::exists(phoneDir + "/device.json"));
    CHECK((QFile(phoneDir + "/device.json").permissions() & (QFileDevice::ReadOther | QFileDevice::ReadGroup)) == 0); /* its key is in there */

    /* the computer shows it, with the same six digits, and says so */
    auto *devices = static_cast<JsonListModel *>(A.devices());
    CHECK(until([&] { return A.pendingDevices() == 1; }));
    const QJsonObject d = devices->items().value(0);
    CHECK(d.value("name").toString() == "My phone" && d.value("check").toString() == phone.check() && d.value("state").toString() == "pending");
    CHECK(until([&] { return newDevice.count() == 1; }));
    CHECK(until([&] { return A.pairingLink().isEmpty(); }));   /* used: no longer shown */

    /* waiting is all it can do */
    CHECK(phone.state() == "waiting");
    A.acceptDevice(d.value("id").toString());
    CHECK(until([&] { return phone.state() == "ready"; }));
    CHECK(until([&] { return A.pendingDevices() == 0; }));

    /* ---- the phone uses Alice's Puddle: her friends, her chats, sending as her ---- */
    auto *people_p = static_cast<JsonListModel *>(P.people());
    CHECK(until([&] { return row(people_p, "id", bob.uid).value("name").toString() == "Bob"; }));
    CHECK(P.problem().isEmpty() && P.connected());
    {
        /* and stays connected: answers over a connection already open carry no certificate in Qt, but are still believed */
        QSignalSpy flips(&P, &Chats::connectedChanged);
        until([] { return false; }, 2000);
        CHECK(flips.count() == 0 && P.connected() && P.problem().isEmpty());
        if (flips.count())
            fprintf(stderr, "flipped %d times: %s\n", int(flips.count()), qPrintable(P.problem()));
    }
    P.open(bob.uid);
    P.send("sent from my phone");
    B.open(alice.uid);
    auto *msgs_b = static_cast<JsonListModel *>(B.messages());
    CHECK(until([&] { return row(msgs_b, "body", "sent from my phone").value("outgoing").toBool() == false && msgs_b->rowCount() > 0; }));
    auto *msgs_a = static_cast<JsonListModel *>(A.messages());
    A.open(bob.uid);
    CHECK(until([&] { return !row(msgs_a, "body", "sent from my phone").isEmpty(); }));   /* it is Alice's, on the computer too */
    /* pictures come the same way (raw bytes, signed for) */
    {
        int st = -1;
        P.api()->getBytes("/health", [&](int s, const QByteArray &) { st = s; });
        CHECK(until([&] { return st != -1; }) && st == 200);
    }

    /* files too: uploaded in signed chunks, and downloaded straight from the Puddle's disk, hashed on the way and kept only
     * because the Puddle signed for exactly those bytes */
    {
        const int size = (1 << 20) + 5000;
        QByteArray bytes(size, 0);
        for (int i = 0; i < size; i++)
            bytes[i] = char(i * 7 + (i >> 11));
        QString token, fid;
        int st = -1;
        P.api()->post("/api/v1/files/uploads/create", QJsonObject{ { "size", size } }, [&](int s, const QJsonDocument &d) {
            st = s;
            token = d.object().value("upload").toString();
        });
        CHECK(until([&] { return st != -1; }) && st == 201 && token.size() == 32);
        for (int k = 0; k < 2; k++) {
            st = -1;
            P.api()->postBytes(QString("/api/v1/files/uploads/%1/chunks/%2").arg(token).arg(k), bytes.mid(k << 20, 1 << 20),
                               [&](int s, const QJsonDocument &) { st = s; });
            CHECK(until([&] { return st != -1; }) && st == 200);
        }
        st = -1;
        P.api()->post(QString("/api/v1/files/uploads/%1/finish").arg(token), QJsonObject{}, [&](int s, const QJsonDocument &d) {
            st = s;
            fid = d.object().value("id").toString();
        });
        CHECK(until([&] { return st != -1; }) && st == 201 && fid.size() == 64);
        const QString dest = tmp.path() + "/fetched.bin";
        int done = -1;
        qint64 seen = 0;
        P.api()->download(QString("/api/v1/files/%1/content").arg(fid), dest, [&](qint64 got, qint64) { seen = got; },
                          [&](bool ok) { done = ok; });
        CHECK(until([&] { return done != -1; }, 30000) && done == 1 && seen >= size); /* sealed on the way: a little more than the file */
        QFile got(dest);
        CHECK(got.open(QIODevice::ReadOnly) && got.readAll() == bytes);
        CHECK(!QFile::exists(dest + ".part") && P.problem().isEmpty());
    }

    /* a Pool made from a connected app is made on the Puddle, and the computer there has it too */
    {
        auto *pools = static_cast<Pools *>(P.pools());
        QSignalSpy made(pools, &Pools::joined), failed(pools, &Pools::joinFailed);
        pools->create("Made from away");
        CHECK(until([&] { return made.count() + failed.count() > 0; }) && made.count() == 1);
        auto *at_home = static_cast<JsonListModel *>(static_cast<Pools *>(A.pools())->list());
        CHECK(until([&] { return !row(at_home, "name", "Made from away").isEmpty(); }));
    }

#ifdef PUDDLE_HAVE_CALLS
    /* ---- calls on the phone (docs/calls.md, "On a phone"): it answers Bob, sets up a leg of its own to Alice's Puddle,
     * and the Puddle passes the Opus frames between that leg and Bob ---- */
    {
        puddle_calls *bobEngine = puddle_server_calls(bob.srv), *aliceEngine = puddle_server_calls(alice.srv);
        CHECK(bobEngine && aliceEngine);
        struct Heard {
            std::mutex mu;
            QList<QByteArray> frames;
            QSet<QString> from;
            int count() { std::lock_guard<std::mutex> g(mu); return int(frames.size()); }
            void clear() { std::lock_guard<std::mutex> g(mu); frames.clear(); from.clear(); }
        } atBob, atPhone;
        puddle_calls_on_audio(bobEngine, [](void *u, const char *, const char *from, const unsigned char *f, size_t n, uint32_t) {
            auto *h = static_cast<Heard *>(u);
            std::lock_guard<std::mutex> g(h->mu);
            h->frames.append(QByteArray(reinterpret_cast<const char *>(f), qsizetype(n)));
            h->from.insert(QString::fromLatin1(from));
        }, &atBob);
        Calls &pc = *P.callModel(), &ac = *A.callModel(), &bc = *B.callModel();
        CallLeg *leg = pc.leg();
        CHECK(leg && !ac.leg() && !bc.leg());
        leg->setOnFrame([&](const QString &from, uint32_t, const QByteArray &f) {
            std::lock_guard<std::mutex> g(atPhone.mu);
            atPhone.frames.append(f);
            atPhone.from.insert(from);
        });
        auto frame = [](char tag, int i) { return QByteArray(1, tag) + QByteArray::number(i) + QByteArray(40, char(i)); };
        /* video: an H.264-shaped access unit (SPS, PPS, a picture of 5000 bytes, none of them zero), many packets long */
        auto au = [](char tag, int i) {
            const QByteArray sc("\x00\x00\x00\x01", 4);
            QByteArray pic(5000, '\0');
            for (int k = 0; k < pic.size(); k++)
                pic[k] = char(1 + (k + i) % 250);
            return sc + QByteArray("\x67\x42\xc0\x1f", 4) + sc + QByteArray("\x68\xce\x3c\x80", 4) + sc + QByteArray("\x65", 1) + QByteArray(1, tag) +
                   QByteArray(1, char(i + 1)) + pic;
        };
        struct Seen {
            std::mutex mu;
            QList<QByteArray> aus;
            QSet<QString> from;
            int count() { std::lock_guard<std::mutex> g(mu); return int(aus.size()); }
            void clear() { std::lock_guard<std::mutex> g(mu); aus.clear(); from.clear(); }
        } videoAtBob, videoAtPhone;
        puddle_calls_on_video(bobEngine, [](void *u, const char *, const char *from, const unsigned char *f, size_t n, uint32_t) {
            auto *h = static_cast<Seen *>(u);
            std::lock_guard<std::mutex> g(h->mu);
            h->aus.append(QByteArray(reinterpret_cast<const char *>(f), qsizetype(n)));
            h->from.insert(QString::fromLatin1(from));
        }, &videoAtBob);
        leg->setOnVideo([&](const QString &from, uint32_t, const QByteArray &a) {
            std::lock_guard<std::mutex> g(videoAtPhone.mu);
            videoAtPhone.aus.append(a);
            videoAtPhone.from.insert(from);
        });

        /* Bob rings: the phone and the computer both ring; the phone answers */
        QSignalSpy rangPhone(&pc, &Calls::ringing), rangComputer(&ac, &Calls::ringing);
        bc.call(alice.uid);
        CHECK(until([&] { return pc.state() == "ringing" && ac.state() == "ringing"; }));
        CHECK(rangPhone.count() == 1 && rangComputer.count() == 1 && pc.elsewhere().isEmpty());
        const QString id = pc.callId();
        pc.accept();
        CHECK(until([&] { return pc.state() == "active" && pc.here() && leg->connected(); }));
        CHECK(leg->callId() == id);
        /* the computer sees where it went, and has no sound of its own */
        CHECK(until([&] { return ac.state() == "active" && !ac.here() && ac.elsewhere() == "on My phone"; }));
        {
            const unsigned char f[3] = { 1, 2, 3 };
            CHECK(puddle_call_send_audio(aliceEngine, id.toUtf8().constData(), f, sizeof f) == -1);
        }
        int st = -1;
        QJsonObject item;
        CHECK(until([&] {
            st = -1;
            A.api()->get("/api/v1/calls/" + id, [&](int s, const QJsonDocument &d) { st = s, item = d.object(); });
            until([&] { return st != -1; });
            return item.value("media").toBool();
        }));
        CHECK(item.value("device").toObject().value("name").toString() == "My phone");
        /* frames both ways: Bob's reach the phone, the phone's reach Bob */
        for (int i = 0; i < 30; i++) {
            const QByteArray f = frame('b', i);
            puddle_call_send_audio(bobEngine, id.toUtf8().constData(), reinterpret_cast<const unsigned char *>(f.constData()), size_t(f.size()));
            CHECK(leg->send(frame('p', i)));
            until([] { return false; }, 20);
        }
        CHECK(until([&] { return atPhone.count() >= 25 && atBob.count() >= 25; }));
        {
            std::lock_guard<std::mutex> g(atPhone.mu);
            CHECK(atPhone.frames.value(0).startsWith('b') && atPhone.frames.contains(frame('b', 29)));
        }
        {
            std::lock_guard<std::mutex> g(atBob.mu);
            CHECK(atBob.frames.value(0).startsWith('p') && atBob.frames.contains(frame('p', 29)));
        }
        /* video both ways on the leg: Bob's camera reaches the phone on its "video" track, and the phone's reaches Bob */
        for (int i = 0; i < 15; i++) {
            const QByteArray a = au('b', i);
            puddle_call_send_video(bobEngine, id.toUtf8().constData(), reinterpret_cast<const unsigned char *>(a.constData()), size_t(a.size()));
            leg->sendVideo(au('p', i));
            until([] { return false; }, 66);
        }
        CHECK(until([&] { return videoAtPhone.count() >= 12 && videoAtBob.count() >= 12; }));
        {
            std::lock_guard<std::mutex> g(videoAtPhone.mu);
            CHECK(videoAtPhone.aus.contains(au('b', 14)) && videoAtPhone.from == QSet<QString>{ "" });
        }
        {
            std::lock_guard<std::mutex> g(videoAtBob.mu);
            CHECK(videoAtBob.aus.contains(au('p', 14)) && videoAtBob.from == QSet<QString>{ alice.uid });
        }
        /* only a phone sets up a leg */
        st = -1;
        A.api()->post("/api/v1/calls/" + id + "/media", QJsonObject{ { "sdp", "v=0" } }, [&](int s, const QJsonDocument &d) {
            st = s;
            item = d.object();
        });
        CHECK(until([&] { return st != -1; }) && st == 400 && item.value("error").toString() == "not_a_phone");
        /* the phone hangs up: Bob hears so, and the leg is gone */
        pc.hangUp();
        CHECK(until([&] { return pc.state().isEmpty() && bc.state().isEmpty() && ac.state().isEmpty(); }));
        CHECK(until([&] { return leg->callId().isEmpty() && !leg->connected(); }));

        /* the phone rings Bob, who answers on his computer */
        atPhone.clear(), atBob.clear();
        pc.call(bob.uid);
        CHECK(until([&] { return bc.state() == "ringing" && pc.state() == "calling" && pc.here(); }));
        CHECK(until([&] { return ac.state() == "calling" && !ac.here() && ac.elsewhere() == "on My phone"; }));
        bc.accept();
        CHECK(until([&] { return pc.state() == "active" && leg->connected() && bc.state() == "active"; }));
        const QString id2 = pc.callId();
        CHECK(id2 != id && leg->callId() == id2);
        for (int i = 0; i < 20; i++) {
            const QByteArray f = frame('b', i);
            puddle_call_send_audio(bobEngine, id2.toUtf8().constData(), reinterpret_cast<const unsigned char *>(f.constData()), size_t(f.size()));
            leg->send(frame('p', i));
            until([] { return false; }, 20);
        }
        CHECK(until([&] { return atPhone.count() >= 15 && atBob.count() >= 15; }));
        /* Bob hangs up */
        bc.hangUp();
        CHECK(until([&] { return pc.state().isEmpty() && leg->callId().isEmpty(); }));

        /* the phone goes (the app is closed, the network gone): it stops asking, so its Puddle ends the call, and Bob's ends */
        pc.call(bob.uid);
        CHECK(until([&] { return bc.state() == "ringing"; }));
        bc.accept();
        CHECK(until([&] { return pc.state() == "active" && leg->connected(); }));
        P.pause();
        CHECK(until([&] { return bc.state().isEmpty() && ac.state().isEmpty(); }, 20000));
        P.resume();
        CHECK(until([&] { return pc.state().isEmpty(); }));

        /* a group call on the phone (docs/calls.md, "Group calls on a phone"): Bob and Alice in a group, Bob starts a call and
         * the phone joins; Bob's frames reach it over its leg's data channel, marked with his number in the call */
        {
            QString gid;
            st = -1;
            B.api()->post("/api/v1/groups/create", QJsonObject{ { "name", "Duo" }, { "members", QJsonArray{ alice.uid } }, { "profile", "main" } },
                          [&](int s, const QJsonDocument &d) { st = s, gid = d.object().value("group").toObject().value("id").toString(); });
            CHECK(until([&] { return st != -1; }) && st == 201);
            CHECK(until([&] {
                st = -1;
                A.api()->post("/api/v1/groups/" + gid + "/accept", QJsonObject{ { "profile", "main" } }, [&](int s, const QJsonDocument &) { st = s; });
                until([&] { return st != -1; });
                return st == 200;
            }));
            CHECK(until([&] {
                puddle_group g;
                if (puddle_groups_get(puddle_server_groups(bob.srv), gid.toUtf8().constData(), &g) != 0)
                    return false;
                const bool two = puddle_group_count(&g, PUDDLE_GM_MEMBER) == 2;
                puddle_group_free(&g);
                return two;
            }));
            atPhone.clear(), atBob.clear();
            bc.callGroup(gid);
            CHECK(until([&] { return pc.state() == "ringing" && pc.group() == gid && ac.state() == "ringing" && bc.state() == "calling"; }));
            CHECK(until([&] { return pc.name() == "Duo"; }) && pc.user() == bob.uid); /* once the phone has the group's name */
            pc.accept();
            CHECK(until([&] { return pc.state() == "active" && pc.here() && leg->connected() && pc.others() == 1 && bc.state() == "active"; }));
            CHECK(until([&] { return ac.state() == "active" && ac.elsewhere() == "on My phone"; }));
            const QString gcall = pc.callId();
            CHECK(leg->callId() == gcall && bc.callId() == gcall);
            for (int i = 0; i < 30; i++) {
                const QByteArray f = frame('g', i);
                puddle_call_send_audio(bobEngine, gcall.toUtf8().constData(), reinterpret_cast<const unsigned char *>(f.constData()), size_t(f.size()));
                leg->send(frame('q', i));
                until([] { return false; }, 20);
            }
            CHECK(until([&] { return atPhone.count() >= 25 && atBob.count() >= 25; }));
            {
                std::lock_guard<std::mutex> g(atPhone.mu);
                CHECK(atPhone.frames.contains(frame('g', 29)) && atPhone.from == QSet<QString>{ "slot:1" });
            }
            {
                std::lock_guard<std::mutex> g(atBob.mu);
                CHECK(atBob.frames.contains(frame('q', 29)) && atBob.from == QSet<QString>{ alice.uid });
            }
            /* Bob's video reaches the phone on the track for his number, "v1"; the phone's reaches Bob */
            videoAtPhone.clear(), videoAtBob.clear();
            for (int i = 0; i < 15; i++) {
                const QByteArray a = au('g', i);
                puddle_call_send_video(bobEngine, gcall.toUtf8().constData(), reinterpret_cast<const unsigned char *>(a.constData()), size_t(a.size()));
                leg->sendVideo(au('q', i));
                until([] { return false; }, 66);
            }
            CHECK(until([&] { return videoAtPhone.count() >= 12 && videoAtBob.count() >= 12; }));
            {
                std::lock_guard<std::mutex> g(videoAtPhone.mu);
                CHECK(videoAtPhone.aus.contains(au('g', 14)) && videoAtPhone.from == QSet<QString>{ "slot:1" } && pc.slotUser(1) == bob.uid);
            }
            {
                std::lock_guard<std::mutex> g(videoAtBob.mu);
                CHECK(videoAtBob.aus.contains(au('q', 14)) && videoAtBob.from == QSet<QString>{ alice.uid });
            }
            /* the phone leaves: Bob carries on alone, and the call is still there for Alice to join */
            pc.hangUp();
            CHECK(until([&] { return pc.state().isEmpty() && leg->callId().isEmpty() && pc.groupCall(gid) == 1; }));
            CHECK(until([&] { return bc.state() == "calling" && bc.others() == 0; }));
            bc.hangUp();
            CHECK(until([&] { return bc.state().isEmpty() && pc.groupCall(gid) == 0; }));
        }
        puddle_calls_on_audio(bobEngine, nullptr, nullptr);
        puddle_calls_on_video(bobEngine, nullptr, nullptr);
        leg->setOnFrame(nullptr);
        leg->setOnVideo(nullptr);
    }
#endif

    /* ...but not managing phones: the Puddle answers that as it would a stranger, and the phone says what it saw */
    {
        P.pause(); /* its own asking, which clears the problem when it gets an answer, waits until this is read */
        until([] { return false; }, 300);
        int st = -1;
        P.api()->get("/api/v1/devices", [&](int s, const QJsonDocument &) { st = s; });
        CHECK(until([&] { return st != -1; }) && st == 0 && P.problem().contains("didn't recognise"));
        P.resume();
    }

    /* ---- the phone is closed and opened again: it remembers ---- */
    {
        Chats P2;
        P2.setInterval(100);
        Phone again(&P2, phoneDir);
        CHECK(again.state() == "ready");
        CHECK(until([&] { return row(static_cast<JsonListModel *>(P2.people()), "id", bob.uid).value("name").toString() == "Bob"; }));
    }

    /* ---- only Alice's Puddle will do. Her id is what the phone goes by: holding some other key for her (as after she rolled
     * hers), it takes the one her chain proves, and believes nothing else ---- */
    {
        ApiClient c;
        QFile df(phoneDir + "/device.json");
        CHECK(df.open(QIODevice::ReadOnly));
        const QByteArray seed = QByteArray::fromHex(QJsonDocument::fromJson(df.readAll()).object().value("seed").toString().toLatin1());
        CHECK(c.configureDevice(QUrl(QString("https://127.0.0.1:%1").arg(alice.cfg.port)), alice.uid, keysOf(bob.cfg.data_dir), seed));
        QSignalSpy rolled(&c, &ApiClient::puddleKeyChanged);
        int st = -1;
        c.get("/health", [&](int s, const QJsonDocument &) { st = s; });
        CHECK(until([&] { return st != -1; }) && st == 200 && rolled.count() == 1 && c.puddleKey() == keysOf(alice.cfg.data_dir));
        /* nor Bob's, at Bob's address, with Alice's key: what answered isn't her Puddle */
        ApiClient c2;
        CHECK(c2.configureDevice(QUrl(QString("https://127.0.0.1:%1").arg(bob.cfg.port)), alice.uid, keysOf(alice.cfg.data_dir), seed));
        st = -1;
        c2.get("/health", [&](int s, const QJsonDocument &) { st = s; });
        CHECK(until([&] { return st != -1; }) && st == 0 && c2.lastProblem().contains("didn't recognise"));
    }

    /* ---- Alice's Puddle gets a new certificate: the phone carries on, nobody asked ---- */
    {
        alice.stop();
        QFile::remove(alice.dir + "/cert.pem");
        QFile::remove(alice.dir + "/key.pem");
        CHECK(alice.start());
        int st = -1;
        P.api()->get("/api/v1/identity", [&](int s, const QJsonDocument &) { st = s; });
        CHECK(until([&] { return st != -1; }) && st == 200);
        CHECK(P.problem().isEmpty());
        /* the computer's own window reads the new certificate when it is started again, as it always has */
        CHECK(A.attach(QUrl(QString("https://127.0.0.1:%1").arg(alice.cfg.port)), alice.dir + "/data/state/owner-token", alice.dir + "/cert.pem"));
    }

    /* ---- unlocking (service/locked.h): the owner lets the phone; Alice's Puddle starts locked; the phone opens it ---- */
    {
        char err[300];
        unsigned char hk[32], got[32];
        const QString devId = d.value("id").toString();
        auto unlockOf = [&] { return row(devices, "id", devId).value("unlock").toString(); };
        auto start = [&](const unsigned char *key) {
            alice.srv = puddle_server_create_unlocked(&alice.cfg, key, err, sizeof err);
            if (alice.srv)
                alice.th = std::thread([s = alice.srv] { puddle_server_run(s); });
            return alice.srv != nullptr;
        };
        auto down = [&] { /* the phone and the window here go on meanwhile, so what they had begun ends */
            std::atomic<bool> done{ false };
            std::thread t([&] { alice.stop(); done = true; });
            until([&] { return done.load(); }, 30000);
            t.join();
        };
        down();
        CHECK(puddle_unlock_setup(&alice.cfg, "a passphrase to type", 0, hk, err, sizeof err) == 0);
        CHECK(start(hk));
        CHECK(until([&] { return unlockOf() == "no"; }) && !phone.canUnlock());
        /* A request made just as a Puddle restarts can go out on a connection to the one that stopped, and fail: the app says so
         * and the person presses again. So does this. */
        auto pressed = [&](const std::function<void()> &press, const std::function<bool()> &done) {
            for (int i = 0; i < 5; i++) {
                press();
                if (until(done, 3000))
                    return true;
            }
            return false;
        };
        {   /* not allowed: a phone can't give itself a way in */
            int st = -1;
            P.api()->post("/device/v1/unlock", QJsonObject{ { "key", QString(64, QLatin1Char('a')) } }, [&](int s, const QJsonDocument &) { st = s; });
            CHECK(until([&] { return st != -1; }) && st == 404);
        }
        CHECK(pressed([&] { A.allowUnlock(devId, true); }, [&] { return unlockOf() == "set" && phone.canUnlock(); }));

        static std::atomic<int> stop;
        std::atomic<int> rc;
        std::thread locked;
        auto lock = [&] {
            down();
            stop = 0;
            rc = 99;
            locked = std::thread([&] { rc = puddle_locked_serve(&alice.cfg, [] { return stop.load(); }, got, err, sizeof err); });
        };
        lock();
        CHECK(until([&] { return phone.locked(); }));
        CHECK(phone.state() == "ready" && phone.canUnlock());
        CHECK(pressed([&] { phone.unlock(); }, [&] { return rc == 0; }));
        if (rc != 0)
            stop = 1; /* or a failure here waits on a locked Puddle for ever */
        locked.join();
        CHECK(rc == 0 && !memcmp(got, hk, 32));
        CHECK(start(got));
        CHECK(until([&] { return !phone.locked() && P.connected(); }));
        /* closed and opened again, it still has its key */
        {
            Chats P2;
            Phone again(&P2, phoneDir);
            CHECK(again.canUnlock());
        }
        /* another start: what was recorded from the first one is no use, its key being gone; the phone's own still is */
        lock();
        CHECK(until([&] { return phone.locked(); }));
        CHECK(rc == 99);
        stop = 1;
        locked.join();
        CHECK(rc == 1);
        CHECK(start(hk));
        /* taken away: the keyring no longer has it, and the phone forgets its key */
        CHECK(pressed([&] { A.allowUnlock(devId, false); }, [&] { return unlockOf() == "no" && !phone.canUnlock(); }));
        puddle_storage *st = puddle_storage_open_files(alice.cfg.data_dir, err, sizeof err);
        CHECK(st && !puddle_keyring_has_device(st, devId.toUtf8().constData()));
        puddle_storage_close(st);
        lock();
        CHECK(until([&] { return phone.locked(); }) && !phone.canUnlock());
        stop = 1;
        locked.join();
        CHECK(start(hk));
        CHECK(until([&] { return !phone.locked(); }));
        /* removing the phone takes its way in with it */
        CHECK(pressed([&] { A.allowUnlock(devId, true); }, [&] { return unlockOf() == "set" && phone.canUnlock(); }));
    }

    /* ---- removed on the computer: the phone is shut out, and says why ---- */
    CHECK(until([&] { return devices->rowCount() == 1; }));
    QSignalSpy failedA(&A, &Chats::failed);
    A.revokeDevice(d.value("id").toString());
    if (!until([&] { return devices->rowCount() == 0; }, 3000))
        fprintf(stderr, "revoke: failed=%d rows=%d\n", int(failedA.count()), devices->rowCount());
    CHECK(until([&] { return devices->rowCount() == 0; }));
    {
        char err[300];
        puddle_storage *st = puddle_storage_open_files(alice.cfg.data_dir, err, sizeof err);
        CHECK(st && !puddle_keyring_has_device(st, d.value("id").toString().toUtf8().constData()));
        puddle_storage_close(st);
    }
    {
        int st = -1;
        P.api()->get("/api/v1/identity", [&](int s, const QJsonDocument &) { st = s; });
        CHECK(until([&] { return st != -1; }) && st == 0);
        CHECK(P.problem().contains("didn't recognise") || P.problem().contains("no longer"));
    }
    /* and it can start over */
    phone.forget();
    CHECK(phone.state() == "unpaired" && !QFile::exists(phoneDir + "/device.json"));

    return failures ? 1 : 0;
}
