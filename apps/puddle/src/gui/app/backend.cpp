#include "backend.h"

#include "federation/calls.h"

#include <QStandardPaths>

#include <QClipboard>
#include <QCoreApplication>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QKeySequence>
#include <QDateTime>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QSaveFile>
#include <QSysInfo>
#include <QSysInfo>
#include <QThread>
#include <QThreadPool>
#include <QSettings>

#include <openssl/crypto.h>

#include "dock.h"

extern "C" {
#include "federation/join.h"
#include "federation/own.h"
#include "core/auth.h"
#include "core/keyring.h"
#include "platform/keychain.h"
#include "service/unlock.h"
#include "core/backup.h"
#include "core/devices.h"
#include "core/identity.h"
#include "core/link.h"
#include "http/router.h"
#include "base/log.h"
}

namespace {

constexpr int kMaxLogLines = 1000;
Backend *g_self;

void logSink(puddle_log_level level, const char *msg, void *)
{
    const QString line = QStringLiteral("%1: %2").arg(QLatin1String(puddle_log_level_name(level)), QString::fromUtf8(msg));
    // Called from connection threads; hop to the GUI thread.
    if (Backend *self = g_self)
        QMetaObject::invokeMethod(self, [self, line] { self->append(line); }, Qt::QueuedConnection);
}

} // namespace

Backend::Backend(QObject *parent) : QObject(parent)
{
    qApp->installEventFilter(this);
    developerMode_ = QSettings().value("developerMode", false).toBool();
    // asks the owner once, at launch, rather than when the first message arrives while they are away
    puddle_notify_init([](const char *who, void *ctx) { emit static_cast<Backend *>(ctx)->notificationClicked(QString::fromUtf8(who)); }, this);

    char cfgPath[PUDDLE_PATH_MAX];
    if (puddle_config_default_path(cfgPath, sizeof cfgPath) == 0) {
        themePath_ = QFileInfo(QString::fromUtf8(cfgPath)).absoluteDir().filePath("theme.yaml");
        // watch the folder too, so a theme file made while the app runs is noticed
        connect(&themeWatch_, &QFileSystemWatcher::fileChanged, this, &Backend::loadTheme);
        connect(&themeWatch_, &QFileSystemWatcher::directoryChanged, this, &Backend::loadTheme);
        themeWatch_.addPath(QFileInfo(themePath_).absolutePath());
        loadTheme();
    }

    connect(chats_.callModel(), &Calls::changed, this, &Backend::followCall);
    connect(chats_.callModel(), &Calls::mutedChanged, this, [this] { audio_.setMuted(chats_.callModel()->muted()); });
    connect(chats_.callModel(), &Calls::cameraChanged, this, &Backend::followCall);
    connect(chats_.callModel(), &Calls::screenChanged, this, &Backend::followCall);
    // sharing a screen that stopped by itself (the system's prompt turned down, or the screen went): the switch goes off too
    connect(&video_, &CallVideo::screenChanged, this, [this] {
        if (video_.screenOn())
            return;
        if (soundFor_ == QLatin1String("voice") && chats_.pondList()->voiceScreen())
            chats_.pondList()->setVoiceScreen(false);
        else if (soundFor_ == QLatin1String("call") && chats_.callModel()->screen())
            chats_.callModel()->setScreen(false);
    });
    connect(chats_.pondList(), &Ponds::voiceChanged, this, &Backend::followCall);
    {
        QSettings s;
        talkMode_ = s.value("voice/talkMode", "voice").toString() == QLatin1String("push") ? QStringLiteral("push") : QStringLiteral("voice");
        pushKey_ = s.value("voice/pushKey", 0).toInt();
        videoOrder_ = s.value("video/order", "arrival").toString() == QLatin1String("speaking") ? QStringLiteral("speaking") : QStringLiteral("arrival");
        audio_.gate().setThreshold(qBound(-80.0, s.value("voice/threshold", TalkGate::kDefaultThreshold).toDouble(), 0.0));
    }
    speakTimer_.setInterval(150);
    connect(&speakTimer_, &QTimer::timeout, this, &Backend::sampleSpeaking);
    connect(&video_, &CallVideo::cameraFailed, this, [this](const QString &why) { append(QStringLiteral("warning: call: camera: ") + why); });

    connect(&chats_, &Chats::profilesChanged, this, &Backend::startedChanged); /* a phone's myLink, from the Puddle */

    char err[512];
    if (puddle_config_load(&cfg_, nullptr, err, sizeof err) == 0)
        haveConfig_ = true;
    else
        configError_ = QString::fromUtf8(err);

    // What this app is: a phone always uses a Puddle elsewhere; anywhere else it is what the owner chose on the first run. Before
    // that was remembered, an identity here meant "here" and a pairing meant "remote", so whoever had either isn't asked.
    QString m = phoneMode() ? QStringLiteral("remote") : savedMode();
    if (m == QLatin1String("ask")) {
        m.clear();
    } else if (m != QLatin1String("here") && m != QLatin1String("remote")) {
        m.clear();
        if (haveConfig_ && puddle_identity_exists(cfg_.data_dir))
            m = QStringLiteral("here");
        else if (QFile::exists(phoneDir() + QStringLiteral("/device.json")))
            m = QStringLiteral("remote");
        if (!m.isEmpty())
            saveMode(m);
    }
    if (m == QLatin1String("here"))
        startHere();
    else if (m == QLatin1String("remote"))
        startRemote();
}

QString Backend::savedMode()
{
    return QSettings().value("mode").toString();
}

void Backend::saveMode(const QString &mode)
{
    QSettings().setValue("mode", mode);
}

bool Backend::hasLocalPuddle() const
{
    return haveConfig_ && puddle_identity_exists(cfg_.data_dir) && !puddle_identity_unconfirmed(cfg_.data_dir);
}

void Backend::startHere()
{
    mode_ = QStringLiteral("here");
    if (!haveConfig_) {
        setError(configError_);
        emit modeChanged();
        return;
    }
    applyLogLevel();

    // No identity, or one whose phrase was shown but never confirmed: setup comes first, and the
    // server stays off until the owner has written the phrase down.
    setupRedo_ = puddle_identity_unconfirmed(cfg_.data_dir) != 0;
    needsSetup_ = setupRedo_ || !puddle_identity_exists(cfg_.data_dir);
    emit modeChanged();
    emit needsSetupChanged();
    if (!needsSetup_)
        startServer();
}

void Backend::startRemote()
{
    mode_ = QStringLiteral("remote");
    phone_ = new Phone(&chats_, phoneDir(), this);
    connect(phone_, &Phone::changed, this, &Backend::startedChanged);
    emit modeChanged();
    emit startedChanged();
}

bool Backend::choose(const QString &mode)
{
    if (!mode_.isEmpty() || (mode != QLatin1String("here") && mode != QLatin1String("remote")))
        return false;
    setError(QString());
    saveMode(mode);
    if (mode == QLatin1String("here"))
        startHere();
    else
        startRemote();
    return true;
}

bool Backend::unchoose()
{
    if (phoneMode() || mode_.isEmpty())
        return false;
    if (phone_) {
        if (phone_->state() != QLatin1String("unpaired"))
            return false; /* paired, or asking: Disconnect first */
        phone_->deleteLater();
        phone_ = nullptr;
    } else {
        if (srv_ || hasLocalPuddle())
            return false; /* there is a Puddle here: Settings asks again, with a restart */
        char err[512];
        if (haveConfig_ && puddle_identity_unconfirmed(cfg_.data_dir) &&
            puddle_identity_discard_unconfirmed(cfg_.data_dir, err, sizeof err) < 0) { /* never used: nothing is lost */
            setError(QString::fromUtf8(err));
            return false;
        }
        needsSetup_ = setupRedo_ = false;
        emit needsSetupChanged();
    }
    mode_.clear();
    saveMode(QStringLiteral("ask"));
    setError(QString());
    emit modeChanged();
    emit startedChanged();
    return true;
}

bool Backend::askAgain()
{
    if (phoneMode())
        return false;
    saveMode(QStringLiteral("ask"));
    if (!restartApp()) {
        saveMode(mode_);
        return false;
    }
    return true;
}

void Backend::joinPuddle(const QString &link, int historyDays)
{
    if (joining_ || mode_ != QLatin1String("here") || !haveConfig_ || !needsSetup_)
        return;
    char err[512];
    if ((puddle_identity_unconfirmed(cfg_.data_dir) && puddle_identity_discard_unconfirmed(cfg_.data_dir, err, sizeof err) < 0) ||
        puddle_config_set_history(&cfg_, historyDays, err, sizeof err) != 0) {
        joinError_ = QString::fromUtf8(err);
        emit joinChanged();
        return;
    }
    joining_ = true;
    joinCheck_.clear();
    joinError_.clear();
    emit joinChanged();
    joinStop_ = std::make_shared<std::atomic<bool>>(false);
    QString name = QSysInfo::machineHostName();
    if (name.isEmpty() || name == QLatin1String("localhost"))
        name = QSysInfo::prettyProductName();
    name.truncate(32);
    QThreadPool::globalInstance()->start([this, stop = joinStop_, link = link.toUtf8(), name = name.toUtf8(), cfg = cfg_] {
        char err[512] = "", check[7];
        auto report = [&](const QString &address, const QString &error) {
            QMetaObject::invokeMethod(this, [this, stop, address, error] {
                if (!*stop)
                    joined(address, error);
            }, Qt::QueuedConnection);
        };
        puddle_join *j = puddle_join_start(link.constData(), name.constData(), check, err, sizeof err);
        if (!j)
            return report(QString(), QString::fromUtf8(err));
        QMetaObject::invokeMethod(this, [this, stop, code = QString::fromLatin1(check)] {
            if (!*stop) {
                joinCheck_ = code;
                emit joinChanged();
            }
        }, Qt::QueuedConnection);
        int rc = 0;
        for (int i = 0; i < 6000 && rc == 0 && !*stop; i++) { /* ten minutes, looking often enough to be stopped */
            QThread::msleep(100);
            if (i % 20 == 19 && !*stop)
                rc = puddle_join_poll(j, cfg.data_dir, err, sizeof err);
        }
        const QString address = QString::fromUtf8(puddle_join_address(j));
        puddle_join_free(j);
        if (rc == 1)
            report(address, QString());
        else
            report(QString(), rc < 0 ? QString::fromUtf8(err) : tr("Nobody allowed it in time. Make a new link and try again."));
    });
}

void Backend::cancelJoin()
{
    if (joinStop_)
        *joinStop_ = true;
    if (!joining_)
        return;
    joining_ = false;
    joinCheck_.clear();
    joinError_.clear();
    emit joinChanged();
}

void Backend::joined(const QString &address, const QString &error)
{
    joining_ = false;
    joinCheck_.clear();
    joinError_ = error;
    if (error.isEmpty() && puddle_own_link_later(&cfg_, address.toUtf8().constData()) != 0)
        joinError_ = tr("Added, but couldn't note where to copy your chats from. Check the data folder can be written to.");
    emit joinChanged();
    if (!error.isEmpty())
        return;
    needsSetup_ = setupRedo_ = false;
    emit needsSetupChanged();
    startServer();
}

QString Backend::restoreIdentity(const QString &phrase, const QUrl &chainFile)
{
    if (mode_ != QLatin1String("here") || !haveConfig_ || !needsSetup_)
        return tr("There is already an identity here.");
    const QString path = chainFile.isLocalFile() ? chainFile.toLocalFile() : chainFile.toString();
    if (puddle_backup_is(path.toUtf8().constData())) { /* a whole backup: everything comes back */
        char err[512];
        if (puddle_identity_unconfirmed(cfg_.data_dir) && puddle_identity_discard_unconfirmed(cfg_.data_dir, err, sizeof err) < 0)
            return QString::fromUtf8(err);
        QByteArray p = phrase.trimmed().toUtf8();
        const int rc = puddle_backup_restore(&cfg_, path.toUtf8().constData(), p.constData(), nullptr, err, sizeof err);
        p.fill('\0');
        if (rc != 0)
            return QString::fromUtf8(err);
        needsSetup_ = setupRedo_ = false;
        emit needsSetupChanged();
        startServer();
        return running() ? QString() : error_;
    }
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return tr("Couldn't read that file.");
    const QByteArray chain = f.read((1 << 20) + 1);
    if (chain.size() > (1 << 20))
        return tr("That file is too large to be a chain.");
    char err[512];
    if (puddle_identity_unconfirmed(cfg_.data_dir) && puddle_identity_discard_unconfirmed(cfg_.data_dir, err, sizeof err) < 0)
        return QString::fromUtf8(err);
    QByteArray p = phrase.trimmed().toUtf8();
    puddle_identity *id = puddle_identity_restore(cfg_.data_dir, p.constData(), chain.constData(), size_t(chain.size()), err, sizeof err);
    p.fill('\0');
    if (!id)
        return QString::fromUtf8(err);
    puddle_identity_close(id);
    needsSetup_ = setupRedo_ = false;
    emit needsSetupChanged();
    startServer();
    return running() ? QString() : error_;
}

// Frames from the friend, on one of the Puddle's network threads: into the jitter buffer, which is safe for that.
static void onCallFrame(void *user, const char *, const char *from, const unsigned char *frame, size_t len, uint32_t rtpTs)
{
    static_cast<CallAudio *>(user)->received(QString::fromLatin1(from), rtpTs, QByteArray(reinterpret_cast<const char *>(frame), qsizetype(len)));
}

// A sender's video, on a network thread: to the decoder's thread.
static void onCallVideo(void *user, const char *, const char *from, const unsigned char *au, size_t len, uint32_t rtpTs)
{
    static_cast<CallVideo *>(user)->received(QString::fromLatin1(from), rtpTs, QByteArray(reinterpret_cast<const char *>(au), qsizetype(len)));
}

// The sound runs while this device has an active call: through the Puddle in this process (the window), or a phone's leg.
// So does the video, with the camera on when the owner turns it on. Or while the window is in a Pond's voice channel (one at
// a time: the Puddle never has both), through the Puddle, with the microphone going as the owner chose (applyTalk).
void Backend::followCall()
{
    Calls *calls = chats_.callModel();
    Ponds *ponds = chats_.pondList();
    CallLeg *leg = calls->leg();
    puddle_calls *engine = srv_ ? puddle_server_calls(srv_) : nullptr;
    const bool callLive = calls->state() == QLatin1String("active") && calls->here() && (engine || leg);
    const bool voiceLive = !callLive && engine && ponds->voiceState() == QLatin1String("active");
    const QString want = callLive ? QStringLiteral("call") : voiceLive ? QStringLiteral("voice") : QString();
    if (audio_.running() && want != soundFor_) { /* ended, or the one changed for the other: stop, then start what is wanted */
        if (soundFor_ == QLatin1String("call") && leg) {
            leg->setOnFrame(nullptr);
            leg->setOnVideo(nullptr);
        } else if (engine) {
            puddle_calls_on_audio(engine, nullptr, nullptr);
            puddle_calls_on_video(engine, nullptr, nullptr);
        }
        audio_.stop();
        video_.stop();
        speakTimer_.stop();
        soundFor_.clear();
        sampleSpeaking();
    }
    if (voiceLive) {
        if (!audio_.running()) {
            soundFor_ = want;
            puddle_calls_on_audio(engine, onCallFrame, &audio_);
            audio_.start([engine](const QByteArray &frame) {
                puddle_voice_send_audio(engine, reinterpret_cast<const unsigned char *>(frame.constData()), size_t(frame.size()));
            });
            puddle_calls_on_video(engine, onCallVideo, &video_);
            video_.start(
                [engine](const QByteArray &au) { puddle_voice_send_video(engine, reinterpret_cast<const unsigned char *>(au.constData()), size_t(au.size()), 0); },
                [engine](const QByteArray &au) { puddle_voice_send_video(engine, reinterpret_cast<const unsigned char *>(au.constData()), size_t(au.size()), 1); });
            speakTimer_.start();
            append(QStringLiteral("info: voice: sound on (microphone %1, speaker %2)")
                       .arg(audio_.hasInput() ? QStringLiteral("yes") : QStringLiteral("none"), audio_.hasOutput() ? QStringLiteral("yes") : QStringLiteral("none")));
        }
        audio_.setMuted(ponds->voiceMuted());
        applyTalk();
        video_.setCamera(ponds->voiceCamera());
        video_.setScreen(ponds->voiceScreen());
        return;
    }
    const bool live = callLive;
    if (live && !audio_.running()) {
        soundFor_ = want;
        speakTimer_.start();
        audio_.gate().setMode(TalkGate::Open); /* a call: the microphone always goes, unless muted */
        audio_.setMuted(calls->muted());
        if (leg) {
            leg->setOnFrame([a = &audio_](const QString &from, uint32_t ts, const QByteArray &frame) { a->received(from, ts, frame); });
            audio_.start([leg](const QByteArray &frame) { leg->send(frame); });
            leg->setOnVideo([v = &video_](const QString &from, uint32_t ts, const QByteArray &au) { v->received(from, ts, au); });
            video_.start([leg](const QByteArray &au) { leg->sendVideo(au); });
        } else {
            const QByteArray id = calls->callId().toUtf8();
            puddle_calls_on_audio(engine, onCallFrame, &audio_);
            audio_.start([engine, id](const QByteArray &frame) {
                puddle_call_send_audio(engine, id.constData(), reinterpret_cast<const unsigned char *>(frame.constData()), size_t(frame.size()));
            });
            puddle_calls_on_video(engine, onCallVideo, &video_);
            video_.start(
                [engine, id](const QByteArray &au) {
                    puddle_call_send_video(engine, id.constData(), reinterpret_cast<const unsigned char *>(au.constData()), size_t(au.size()));
                },
                [engine, id](const QByteArray &au) {
                    puddle_call_send_screen(engine, id.constData(), reinterpret_cast<const unsigned char *>(au.constData()), size_t(au.size()));
                });
        }
        append(QStringLiteral("info: call: sound on (microphone %1, speaker %2%3)")
                .arg(audio_.hasInput() ? QStringLiteral("yes") : QStringLiteral("none"), audio_.hasOutput() ? QStringLiteral("yes") : QStringLiteral("none"),
                     CallAudio::built() ? QString() : QStringLiteral("; built without Opus, so silent")));
    }
    video_.setCamera(live && calls->camera());
    video_.setScreen(live && calls->screen());
}

void Backend::applyTalk()
{
    if (soundFor_ != QLatin1String("voice"))
        return;
    audio_.gate().setMode(talkMode_ == QLatin1String("push") ? TalkGate::PushToTalk : TalkGate::VoiceActivity);
}

// Who is talking in the voice channel, from the frames arriving (and this end, from its own gate), a few times a second.
void Backend::sampleSpeaking()
{
    QStringList now;
    double level = -100;
    if (!soundFor_.isEmpty()) {
        now = audio_.speaking();
        if (audio_.talking())
            now << QStringLiteral("self");
        level = audio_.gate().lastLevel();
    }
    now.sort();
    if (now == speaking_ && qAbs(level - micLevel_) < 1)
        return;
    speaking_ = now;
    micLevel_ = level;
    emit speakingChanged();
}

void Backend::setTalkMode(const QString &mode)
{
    const QString m = mode == QLatin1String("push") ? QStringLiteral("push") : QStringLiteral("voice");
    if (m == talkMode_)
        return;
    talkMode_ = m;
    QSettings().setValue("voice/talkMode", m);
    audio_.gate().setPushed(false);
    applyTalk();
    emit talkChanged();
}

void Backend::setTalkThreshold(double dbfs)
{
    dbfs = qBound(-80.0, dbfs, 0.0);
    if (qAbs(dbfs - audio_.gateThreshold()) < 0.01)
        return;
    audio_.gate().setThreshold(dbfs);
    QSettings().setValue("voice/threshold", dbfs);
    emit talkChanged();
}

void Backend::setVideoOrder(const QString &order)
{
    const QString o = order == QLatin1String("speaking") ? QStringLiteral("speaking") : QStringLiteral("arrival");
    if (o == videoOrder_)
        return;
    videoOrder_ = o;
    QSettings().setValue("video/order", o);
    emit videoOrderChanged();
}

void Backend::setPushKey(int key)
{
    if (key == pushKey_)
        return;
    pushKey_ = key;
    QSettings().setValue("voice/pushKey", key);
    emit talkChanged();
}

QString Backend::pushKeyName() const
{
    return pushKey_ ? QKeySequence(pushKey_).toString(QKeySequence::NativeText) : QString();
}

bool Backend::canDrawQr() const
{
#ifdef PUDDLE_HAVE_QRENCODE /* set on the app when libqrencode is found; see qrimage.h */
    return true;
#else
    return false;
#endif
}

bool Backend::phoneMode()
{
    return qEnvironmentVariableIsSet("PUDDLE_PHONE") || QCoreApplication::arguments().contains(QStringLiteral("--phone"));
}

QString Backend::phoneDir()
{
    const QString d = qEnvironmentVariable("PUDDLE_PHONE_DIR");
    return d.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/phone") : d;
}

QVariantMap Backend::parseTheme(const QByteArray &text)
{
    QVariantMap out;
    for (const QByteArray &raw : text.split('\n')) {
        QString line = QString::fromUtf8(raw).trimmed();
        const int colon = line.indexOf(':');
        if (line.startsWith('#') || colon <= 0)
            continue;
        const QString key = line.left(colon).trimmed();
        QString value = line.mid(colon + 1).trimmed();
        if (value.size() >= 2 && (value[0] == '"' || value[0] == '\'')) {
            const int end = value.indexOf(value[0], 1);
            value = end > 0 ? value.mid(1, end - 1) : value.mid(1);
        } else {
            const int hash = value.indexOf(" #");
            if (hash >= 0)
                value = value.left(hash).trimmed();
        }
        if (!key.isEmpty() && !value.isEmpty())
            out.insert(key, value);
    }
    return out;
}

void Backend::loadTheme()
{
    QVariantMap now;
    QFile f(themePath_);
    if (f.open(QIODevice::ReadOnly))
        now = parseTheme(f.read(1 << 16));
    // an editor that saves by replacing the file drops it from the watch list
    if (QFileInfo::exists(themePath_) && !themeWatch_.files().contains(themePath_))
        themeWatch_.addPath(themePath_);
    if (now != theme_) {
        theme_ = now;
        emit themeChanged();
    }
}

Backend::~Backend()
{
    if (CallLeg *leg = chats_.callModel()->leg()) { // a phone: no more frames for a speaker that is going
        leg->setOnFrame(nullptr);
        leg->setOnVideo(nullptr);
        audio_.stop();
        video_.stop();
    }
    cancelJoin();
    QThreadPool::globalInstance()->waitForDone(); // a backup being written
    stopServer();
}

void Backend::stopServer()
{
    if (launcher_.joinable()) { // still being made: it is finished first (what it was doing carries on next start anyway)
        launcher_.join();      // launched() then finds nothing to wait for, and puts the Puddle away
        puddle_server_on_progress(nullptr, nullptr);
        emit startingChanged();
        QCoreApplication::sendPostedEvents(this); // runs launched(), which destroys what was made
    }
    if (!srv_)
        return;
    puddle_calls_on_audio(puddle_server_calls(srv_), nullptr, nullptr); // no more frames for a speaker that is going
    puddle_calls_on_video(puddle_server_calls(srv_), nullptr, nullptr);
    audio_.stop();
    video_.stop();
    chats_.setTakeFile({}, nullptr);
    takePool_.waitForDone();
    puddle_server_stop(srv_);
    worker_.join(); // run() drains in-flight connections before returning
    puddle_log_set_sink(nullptr, nullptr);
    g_self = nullptr;
    puddle_server_destroy(srv_);
    srv_ = nullptr;
    emit startedChanged();
}

bool Backend::makeBackup(const QUrl &file)
{
    if (!srv_ || backingUp_)
        return false;
    backingUp_ = true;
    emit backingUpChanged();
    const QString path = file.isLocalFile() ? file.toLocalFile() : file.toString();
    QThreadPool::globalInstance()->start([this, path, cfg = cfg_, id = puddle_server_identity(srv_)] {
        char err[512] = "";
        const int rc = puddle_backup_write(&cfg, id, path.toUtf8().constData(), nullptr, nullptr, err, sizeof err);
        const QString why = rc == 0 ? QString() : QString::fromUtf8(err);
        QMetaObject::invokeMethod(this, [this, why, path] {
            backingUp_ = false;
            emit backingUpChanged();
            if (why.isEmpty())
                append(QStringLiteral("info: backup written to %1").arg(path));
            emit backupFinished(why, path, false);
        }, Qt::QueuedConnection);
    });
    return true;
}

bool Backend::handOver(const QString &address, const QUrl &file)
{
    if (!srv_ || backingUp_)
        return false;
    puddle_address where;
    const QByteArray addr = address.trimmed().toUtf8();
    if (puddle_address_parse(addr.constData(), &where) != 0) {
        emit backupFinished(tr("That isn't an address: it looks like puddle.example.org:443."), QString(), true);
        return false;
    }
    const QByteArray seed = ApiClient::newDeviceSeed();
    puddle_devkey key;
    if (seed.size() != 32 || puddle_devkey_from_seed(&key, reinterpret_cast<const unsigned char *>(seed.constData())) != 0) {
        emit backupFinished(tr("Could not make a key for this device."), QString(), true);
        return false;
    }
    // Stopped first, for good: what is written is exactly this moment, and nothing happens here after it.
    stopServer();
    char err[512] = "";
    puddle_devices *devs = puddle_devices_open(cfg_.data_dir, err, sizeof err);
    char secret[PUDDLE_PAIR_SECRET_LEN + 1];
    int64_t expires = 0;
    puddle_device dev;
    const int64_t now = QDateTime::currentMSecsSinceEpoch();
    const QByteArray name = QSysInfo::machineHostName().left(PUDDLE_DEVICE_NAME_MAX).toUtf8();
    bool added = devs && puddle_devices_new_secret(devs, now, secret, &expires) == 0 &&
                 puddle_devices_pair(devs, secret, key.pub, name.isEmpty() ? "Puddle" : name.constData(), now, &dev, err, sizeof err) == 0 &&
                 puddle_devices_accept(devs, dev.id, err, sizeof err) == 0;
    if (devs)
        puddle_devices_close(devs);
    if (!added) {
        startServer();
        emit backupFinished(tr("Could not add this device to your Puddle: %1").arg(QString::fromUtf8(err)), QString(), true);
        return false;
    }
    backingUp_ = true;
    emit backingUpChanged();
    const QString path = file.isLocalFile() ? file.toLocalFile() : file.toString();
    const QString target = QString::fromUtf8(where.address);
    const QString devId = QString::fromLatin1(dev.id);
    QThreadPool::globalInstance()->start([this, path, target, seed, devId, cfg = cfg_] {
        char err[512] = "";
        puddle_identity *id = puddle_identity_open(cfg.data_dir, err, sizeof err);
        int rc = id ? puddle_backup_write(&cfg, id, path.toUtf8().constData(), nullptr, nullptr, err, sizeof err) : -1;
        if (id)
            puddle_identity_close(id);
        const QString why = rc == 0 ? QString() : QString::fromUtf8(err);
        QMetaObject::invokeMethod(this, [this, why, path, target, seed, devId] {
            QString problem = why;
            if (problem.isEmpty())
                problem = retireHere(target, seed);
            if (!problem.isEmpty()) { // nothing moved: this device off the list again, and the Puddle back on
                char e[256];
                if (puddle_devices *d = puddle_devices_open(cfg_.data_dir, e, sizeof e)) {
                    puddle_devices_remove(d, devId.toLatin1().constData(), 0, e, sizeof e);
                    puddle_devices_close(d);
                }
                startServer();
            }
            backingUp_ = false;
            emit backingUpChanged();
            emit backupFinished(problem, path, true);
        }, Qt::QueuedConnection);
    });
    return true;
}

QString Backend::retireHere(const QString &address, const QByteArray &seed)
{
    // the Puddle that was here, put aside where nothing starts it again by mistake
    const QString data = QString::fromUtf8(cfg_.data_dir);
    QString aside = data + QStringLiteral(".handed-over");
    for (int n = 2; QFileInfo::exists(aside); n++)
        aside = data + QStringLiteral(".handed-over-%1").arg(n);
    char id[PUDDLE_USER_ID_LEN + 1];
    unsigned char signPub[32], encPub[32];
    {
        char err[512];
        puddle_identity *me = puddle_identity_open(cfg_.data_dir, err, sizeof err);
        if (!me)
            return QString::fromUtf8(err);
        puddle_identity_id(me, id);
        puddle_identity_public(me, signPub, encPub, nullptr);
        puddle_identity_close(me);
    }
    if (!QDir().rename(data, aside))
        return tr("Could not move %1 aside.").arg(data);
    // and this app, a device of that Puddle where it now runs (as Phone keeps it)
    QUrl base;
    base.setScheme(QStringLiteral("https"));
    const int colon = address.lastIndexOf(':');
    QString host = address.left(colon);
    if (host.startsWith('[') && host.endsWith(']'))
        host = host.mid(1, host.size() - 2);
    base.setHost(host);
    base.setPort(address.mid(colon + 1).toInt());
    QDir().mkpath(phoneDir());
    QSaveFile f(phoneDir() + QStringLiteral("/device.json"));
    if (!f.open(QIODevice::WriteOnly)) {
        QDir().rename(aside, data);
        return tr("Could not save where your Puddle is now.");
    }
    f.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    const QJsonObject o{ { "base", base.toString() },
                         { "puddle", QString::fromLatin1(id) },
                         { "puddle_key", QString::fromLatin1((QByteArray(reinterpret_cast<const char *>(signPub), 32) +
                                                               QByteArray(reinterpret_cast<const char *>(encPub), 32)).toHex()) },
                         { "seed", QString::fromLatin1(seed.toHex()) },
                         { "state", "active" } };
    f.write(QJsonDocument(o).toJson());
    if (!f.commit()) {
        QDir().rename(aside, data);
        return tr("Could not save where your Puddle is now.");
    }
    saveMode(QStringLiteral("remote"));
    append(QStringLiteral("info: handed over: this Puddle's data is now in %1, and this app will use it at %2").arg(aside, address));
    return QString();
}

bool Backend::restartApp()
{
#if QT_CONFIG(process)
    // An AppImage runs from a mount that goes when it quits: start the image itself, not what is inside it.
    QString program = qEnvironmentVariable("APPIMAGE");
    if (program.isEmpty())
        program = QCoreApplication::applicationFilePath();
    if (!QProcess::startDetached(program, QCoreApplication::arguments().mid(1)))
        return false;
    QCoreApplication::quit();
    return true;
#else
    return false; // iOS: an app can't start itself again
#endif
}

void Backend::setError(const QString &message)
{
    if (error_ == message)
        return;
    error_ = message;
    emit errorChanged();
}

void Backend::startServer()
{
    char err[512];
    unsigned char hk[32];
    const puddle_unlock_result r = puddle_unlock_start(&cfg_, hk, err, sizeof err);
    if (r == PUDDLE_UNLOCK_FAILED) {
        setError(QString::fromUtf8(err));
        return;
    }
    if (r == PUDDLE_UNLOCK_NO_KEYRING) { // a new identity, or one from before encryption: the system's keychain, or a container
                                         // secret, if there is one; else the owner chooses a passphrase
        if (puddle_unlock_setup(&cfg_, nullptr, 1, hk, err, sizeof err) != 0) {
            unlockState_ = QStringLiteral("choose");
            emit unlockChanged();
            return;
        }
    } else if (r == PUDDLE_UNLOCK_ASK) {
        unlockState_ = QStringLiteral("ask");
        emit unlockChanged();
        return;
    }
    launchServer(hk);
    OPENSSL_cleanse(hk, sizeof hk);
}

QString Backend::unlock(const QString &passphrase)
{
    if (unlockState_ != QLatin1String("ask"))
        return QString();
    char err[512];
    unsigned char hk[32];
    QByteArray p = passphrase.trimmed().toUtf8();
    int was_phrase = 0;
    const int rc = puddle_unlock_typed(&cfg_, p.constData(), hk, &was_phrase, err, sizeof err);
    p.fill('\0');
    if (rc != 0)
        return QString::fromUtf8(err);
    if (was_phrase) { // the recovery phrase: the keychain lost its key, or the passphrase was forgotten. A new way in, now.
        puddle_storage *st = puddle_storage_open_files(cfg_.data_dir, err, sizeof err);
        const bool kept = st && puddle_keychain_available() && puddle_keyring_set_keychain(st, hk, err, sizeof err) == 0;
        puddle_storage_close(st);
        if (!kept) {
            unlockState_ = QStringLiteral("choose"); // unlocked; a passphrase for next time (choosePassphrase)
            emit unlockChanged();
            OPENSSL_cleanse(hk, sizeof hk);
            return QString();
        }
    }
    unlockState_.clear();
    emit unlockChanged();
    launchServer(hk);
    OPENSSL_cleanse(hk, sizeof hk);
    return running() ? QString() : error_;
}

QString Backend::choosePassphrase(const QString &passphrase, const QString &again)
{
    if (unlockState_ != QLatin1String("choose"))
        return QString();
    if (passphrase != again)
        return tr("The two aren't the same.");
    if (passphrase.toUtf8().size() < PUDDLE_PASSPHRASE_MIN)
        return tr("A passphrase is at least %1 characters.").arg(PUDDLE_PASSPHRASE_MIN);
    char err[512];
    unsigned char hk[32];
    QByteArray p = passphrase.toUtf8();
    int rc;
    puddle_storage *st = puddle_storage_open_files(cfg_.data_dir, err, sizeof err);
    if (st && puddle_keyring_exists(st)) { // unlocked by the recovery phrase: a new passphrase for the keyring there is
        rc = puddle_storage_history_key(st, hk) == 0 && puddle_keyring_set_passphrase(st, hk, p.constData(), 0, err, sizeof err) == 0 ? 0 : -1;
        if (rc != 0 && !err[0])
            snprintf(err, sizeof err, "it isn't unlocked");
    } else {
        rc = st ? puddle_unlock_setup(&cfg_, p.constData(), 0, hk, err, sizeof err) : -1;
    }
    puddle_storage_close(st);
    p.fill('\0');
    if (rc != 0)
        return QString::fromUtf8(err);
    unlockState_.clear();
    emit unlockChanged();
    launchServer(hk);
    OPENSSL_cleanse(hk, sizeof hk);
    return running() ? QString() : error_;
}

// Making the Puddle can take a while the first time after encryption came in, when it encrypts what it kept before
// (storage/migrate.h): so it is made off the window's thread, which shows how far it is.
void Backend::launchServer(const unsigned char *hk)
{
    if (launcher_.joinable())
        return;
    g_self = this;
    puddle_log_set_sink(logSink, nullptr);
    puddle_server_on_progress(
        [](void *user, const char *stage, uint64_t done, uint64_t total) {
            Backend *self = static_cast<Backend *>(user);
            const QString st = QString::fromLatin1(stage);
            const double p = total ? double(done) / double(total) : -1;
            QMetaObject::invokeMethod(self, [self, st, p] {
                self->startStage_ = st;
                self->startProgress_ = p;
                emit self->startingChanged();
            }, Qt::QueuedConnection);
        },
        this);
    std::array<unsigned char, 32> key{};
    const bool keyed = hk != nullptr;
    if (keyed)
        memcpy(key.data(), hk, key.size());
    startStage_.clear();
    startProgress_ = -1;
    launcher_ = std::thread([this, key, keyed]() mutable {
        char err[512] = "";
        puddle_server *srv = puddle_server_create_unlocked(&cfg_, keyed ? key.data() : nullptr, err, sizeof err);
        OPENSSL_cleanse(key.data(), key.size());
        const QString e = QString::fromUtf8(err);
        QMetaObject::invokeMethod(this, [this, srv, e] { launched(srv, e); }, Qt::QueuedConnection);
    });
    emit startingChanged();
}

void Backend::launched(puddle_server *srv, const QString &err)
{
    if (!launcher_.joinable()) { // stopped while it was being made (stopServer has it)
        if (srv)
            puddle_server_destroy(srv);
        return;
    }
    launcher_.join();
    puddle_server_on_progress(nullptr, nullptr);
    srv_ = srv;
    migrationBackup_ = srv ? QString::fromUtf8(puddle_server_migration_backup(srv)) : QString();
    startStage_.clear();
    emit startingChanged();
    if (!srv_) {
        setError(err);
        puddle_log_set_sink(nullptr, nullptr);
        g_self = nullptr;
        return;
    }

    const QString addr = QString::fromUtf8(cfg_.address);
    listenUrl_ = (addr.contains(':') ? QStringLiteral("https://[%1]:%2") : QStringLiteral("https://%1:%2"))
                     .arg(addr).arg(cfg_.port);
    worker_ = std::thread([s = srv_] { puddle_server_run(s); });
    takePool_.setMaxThreadCount(1);
    chats_.setTakeFile([s = srv_](int fd, char id[65]) { return puddle_server_take_file(s, fd, id); }, &takePool_);

    // The window reads everything through the owner API, as a phone client does. "All interfaces" is reached by loopback.
    QString host = addr;
    if (host == QLatin1String("::") || host == QLatin1String("0.0.0.0"))
        host = host == QLatin1String("::") ? QStringLiteral("::1") : QStringLiteral("127.0.0.1");
    const QString base = (host.contains(':') ? QStringLiteral("https://[%1]:%2") : QStringLiteral("https://%1:%2")).arg(host).arg(cfg_.port);
    {
        char sid[PUDDLE_USER_ID_LEN + 1];
        puddle_identity_id(puddle_server_identity(srv_), sid);
        chats_.setSelf(QString::fromLatin1(sid));
    }
    if (!chats_.attachWithToken(QUrl(base), QByteArray(puddle_server_owner_token(srv_)), QString::fromUtf8(cfg_.dir) + "/cert.pem"))
        setError(QStringLiteral("Could not open the owner token or certificate to talk to your Puddle."));
    char id[PUDDLE_USER_ID_LEN + 1], link[512];
    puddle_identity_id(puddle_server_identity(srv_), id);
    myId_ = QString::fromLatin1(id);
    myLink_ = puddle_make_link(&cfg_, puddle_server_identity(srv_), nullptr, link, sizeof link) ? QString::fromUtf8(link) : QString();
    emit startedChanged();
}

QString Backend::createIdentity()
{
    if (!haveConfig_ || !needsSetup_)
        return QString();
    char err[512], phrase[PUDDLE_PHRASE_LEN + 1];
    setError(QString());

    if (puddle_identity_unconfirmed(cfg_.data_dir) &&
        puddle_identity_discard_unconfirmed(cfg_.data_dir, err, sizeof err) < 0) {
        setError(QString::fromUtf8(err));
        return QString();
    }
    puddle_identity *id = puddle_identity_create(cfg_.data_dir, phrase, err, sizeof err);
    if (!id) {
        setError(QString::fromUtf8(err));
        return QString();
    }
    puddle_identity_close(id);

    const QString result = QString::fromLatin1(phrase);
    memset(phrase, 0, sizeof phrase);
    return result;
}

bool Backend::needsLevee() const
{
    return haveConfig_ && puddle_needs_levee(&cfg_);
}

bool Backend::needsAddress() const
{
    char where[256];
    return haveConfig_ && !needsLevee() && !puddle_my_address(&cfg_, where, sizeof where);
}

QString Backend::setPublicAddress(const QString &address)
{
    char err[256];
    if (!haveConfig_)
        return tr("There is no configuration to save it in.");
    if (puddle_config_set_advertise(&cfg_, address.trimmed().toUtf8().constData(), err, sizeof err) != 0)
        return QString::fromUtf8(err);
    emit needsSetupChanged();
    return QString();
}

bool Backend::finishSetup()
{
    if (!haveConfig_ || !needsSetup_)
        return false;
    if (puddle_identity_confirm(cfg_.data_dir) != 0) {
        setError(QStringLiteral("Could not save your identity. Check that the data folder can be written to."));
        return false;
    }
    needsSetup_ = false;
    setupRedo_ = false;
    emit needsSetupChanged();
    startServer();
    return running() || starting();
}

void Backend::copyText(const QString &text)
{
    if (QClipboard *c = QGuiApplication::clipboard())
        c->setText(text);
}

bool Backend::eventFilter(QObject *watched, QEvent *event)
{
    if (event->type() == QEvent::Quit && !quitting_) {
        quitting_ = true;
        emit quittingChanged();
    }
    /* push to talk: the chosen key, held anywhere in the window (only while the window is in front: a key held elsewhere is
     * the system's to tell, and it doesn't tell everyone) */
    if ((event->type() == QEvent::KeyPress || event->type() == QEvent::KeyRelease) && pushKey_ && talkMode_ == QLatin1String("push")) {
        auto *k = static_cast<QKeyEvent *>(event);
        if (k->key() == pushKey_ && !k->isAutoRepeat() && watched->isWindowType())
            audio_.gate().setPushed(event->type() == QEvent::KeyPress);
    }
    if (event->type() == QEvent::ApplicationDeactivate)
        audio_.gate().setPushed(false); /* a key let go while the window wasn't looking is let go */
    return QObject::eventFilter(watched, event);
}

void Backend::setDeveloperMode(bool on)
{
    if (developerMode_ == on)
        return;
    developerMode_ = on;
    QSettings().setValue("developerMode", on);
    applyLogLevel();
    emit developerModeChanged();
}

// What goes in Activity: what puddle.yaml (or PUDDLE_LOG) says, and everything (debug) while Developer Mode is on.
void Backend::applyLogLevel()
{
    const puddle_log_level chosen = haveConfig_ ? (puddle_log_level)puddle_config_log_level(&cfg_) : PUDDLE_LOG_INFO;
    puddle_log_set_level(developerMode_ ? PUDDLE_LOG_DEBUG : chosen);
}

void Backend::setDockBadge(int count)
{
    puddle_set_dock_badge(count);
}

void Backend::setDockVisible(bool visible)
{
    puddle_set_dock_visible(visible);
}

bool Backend::notify(const QString &title, const QString &body, const QString &who)
{
    return puddle_notify(title.toUtf8().constData(), body.toUtf8().constData(), who.toUtf8().constData());
}

bool Backend::takeFirstHideNotice()
{
    QSettings settings;
    if (settings.value("trayNoticeShown", false).toBool())
        return false;
    settings.setValue("trayNoticeShown", true);
    return true;
}

void Backend::append(const QString &line)
{
    const int row = log_.rowCount();
    log_.insertRows(row, 1);
    log_.setData(log_.index(row), line);
    if (log_.rowCount() > kMaxLogLines)
        log_.removeRows(0, log_.rowCount() - kMaxLogLines);
}
