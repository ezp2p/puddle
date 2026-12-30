#include "pools.h"

#include <QDateTime>
#include <QJsonDocument>
#include <QLocale>
#include <QSet>

#include <algorithm>

Pools::Pools(ApiClient *api, QObject *parent)
    : QObject(parent),
      api_(api),
      list_({ "id", "name", "member", "auth", "seeding" }),
      channels_({ "id", "name", "kind", "voice", "people" }),
      members_({ "id", "name", "isMe", "founder", "auth", "banned", "seeding", "group" }),
      messages_({ "id", "author", "name", "avatar", "text", "files", "ts", "mine", "locked", "grouped", "dayStart" })
{
    timer_.setInterval(1500);
    connect(&timer_, &QTimer::timeout, this, &Pools::refresh);
}

QString Pools::base() const
{
    return QStringLiteral("/api/v1/pools/") + current_;
}

QString Pools::nameOf(const QString &memberId) const
{
    if (memberId == myId())
        return tr("You");
    return nameOf_ ? nameOf_(memberId) : memberId.left(8);
}

void Pools::refresh()
{
    refreshList();
    if (!voicePool_.isEmpty() && voicePool_ != current_)
        refreshVoice(voicePool_);
    if (current_.isEmpty())
        return;
    if (!voiceNames_.value(current_).isEmpty())
        refreshVoice(current_);
    refreshInfo();
    refreshMessages();
}

void Pools::refreshList()
{
    api_->get(QStringLiteral("/api/v1/pools"), [this](int status, const QJsonDocument &doc) {
        if (status != 200)
            return;
        QList<QJsonObject> items;
        for (const QJsonValue &v : doc.object().value("pools").toArray())
            items << v.toObject();
        std::sort(items.begin(), items.end(), [](const QJsonObject &a, const QJsonObject &b) {
            const int by = a.value("name").toString().compare(b.value("name").toString(), Qt::CaseInsensitive);
            return by != 0 ? by < 0 : a.value("id").toString() < b.value("id").toString();
        });
        list_.setItems(items);
    });
}

void Pools::refreshInfo()
{
    const QString pool = current_;
    api_->get(base(), [this, pool](int status, const QJsonDocument &doc) {
        if (pool != current_)
            return;
        if (status == 404) { // left, from here or elsewhere
            close();
            return;
        }
        if (status != 200)
            return;
        const QJsonObject o = doc.object();
        if (o != info_) {
            info_ = o;
            emit infoChanged();
        }
        QList<QJsonObject> channels;
        QHash<QString, QString> voice;
        for (const QJsonValue &v : o.value("channels").toArray()) {
            const QJsonObject c = v.toObject();
            channels << c;
            if (c.value("kind").toString() == QLatin1String("voice"))
                voice.insert(c.value("id").toString(), c.value("name").toString());
        }
        const bool newRooms = voiceNames_.value(pool).isEmpty() && !voice.isEmpty();
        voiceNames_.insert(pool, voice);
        rebuildChannels();
        if (newRooms)
            refreshVoice(pool);
        rebuildMembers();
        // the channel open there last, or the first one; and its name, which can change
        QString name;
        bool there = false;
        for (const QJsonObject &c : channels)
            if (c.value("id").toString() == channel_) {
                there = true;
                name = c.value("name").toString();
            }
        if (!there) {
            QString pick = channelOf_.value(pool);
            if (std::none_of(channels.begin(), channels.end(), [&](const QJsonObject &c) { return c.value("id").toString() == pick; }))
                pick = channels.isEmpty() ? QString() : channels.first().value("id").toString();
            if (pick != channel_)
                openChannel(pick);
        } else if (name != channelName_) {
            channelName_ = name;
            emit channelChanged();
        }
    });
}

void Pools::rebuildChannels()
{
    const QString me = myId();
    const QJsonObject rooms = voiceRooms_.value(current_);
    QList<QJsonObject> items;
    for (const QJsonValue &v : info_.value("channels").toArray()) {
        QJsonObject c = v.toObject();
        if (!c.contains("kind"))
            c.insert("kind", QStringLiteral("text"));
        QJsonArray people;
        for (const QJsonValue &pv : rooms.value(c.value("id").toString()).toObject().value("here").toArray()) {
            QJsonObject p = pv.toObject();
            const QString id = p.value("member").toString();
            p.insert("id", id);
            p.insert("isMe", id == me);
            p.insert("name", nameOf(id));
            people << p;
        }
        c.insert("people", people);
        items << c;
    }
    channels_.setItems(items);
}

void Pools::refreshVoice(const QString &pool)
{
    api_->get(QStringLiteral("/api/v1/pools/%1/voice").arg(pool), [this, pool](int status, const QJsonDocument &doc) {
        if (status != 200 || voiceRooms_.value(pool) == doc.object())
            return;
        voiceRooms_.insert(pool, doc.object());
        if (pool == current_)
            rebuildChannels();
        emit voiceRoomsChanged();
    });
}

QStringList Pools::voicePeople(const QString &pool, const QString &channel) const
{
    QStringList out;
    for (const QJsonValue &v : voiceRooms_.value(pool).value(channel).toObject().value("here").toArray())
        out << v.toObject().value("member").toString();
    return out;
}

QString Pools::poolName(const QString &pool) const
{
    for (const QJsonObject &p : list_.items())
        if (p.value("id").toString() == pool)
            return p.value("name").toString();
    return QString();
}

/* "AU" or "AU-WA", for people: the country by its name */
static QString placeName(const QString &code)
{
    const QLocale::Territory t = QLocale::codeToTerritory(code.left(2));
    const QString country = t == QLocale::AnyTerritory ? code.left(2) : QLocale::territoryToString(t);
    return code.size() > 2 ? QStringLiteral("%1, %2").arg(code.mid(3), country) : country;
}

QVariantList voiceServerChoices(const QJsonArray &servers, const QString &chosen)
{
    QVariantList out;
    QSet<QString> have;
    auto add = [&](const QString &value, const QString &label) {
        if (have.contains(value))
            return;
        have.insert(value);
        out << QVariantMap{ { "value", value }, { "label", label } };
    };
    add(QString(), Pools::tr("Any available"));
    QStringList countries, states;
    for (const QJsonValue &v : servers) {
        const QString at = v.toObject().value("location").toString();
        if (at.size() >= 2)
            countries << at.left(2);
        if (at.size() > 2)
            states << at;
    }
    countries.sort();
    states.sort();
    for (const QString &c : countries)
        add(c, Pools::tr("Country: %1 (%2)").arg(placeName(c), c));
    for (const QString &s : states)
        add(s, Pools::tr("State: %1 (%2)").arg(placeName(s), s));
    for (const QJsonValue &v : servers) {
        const QJsonObject s = v.toObject();
        const QString at = s.value("location").toString(), address = s.value("address").toString();
        if (s.value("id").toString() == QLatin1String("pond")) // a Pond's list: itself, among its voice servers
            add(s.value("id").toString(), Pools::tr("This Pond itself"));
        else
            add(s.value("id").toString(), at.isEmpty() ? Pools::tr("Server: %1").arg(address) : Pools::tr("Server: %1 (%2)").arg(address, at));
    }
    if (!have.contains(chosen))
        add(chosen, Pools::tr("%1 (no server listed now)").arg(chosen.size() > 5 ? chosen.left(8) : chosen));
    return out;
}

QVariantList Pools::voiceChoices(const QString &chosen) const
{
    return voiceServerChoices(info_.value("voice_servers").toArray(), chosen);
}

void Pools::createVoiceChannel(const QString &name, const QString &choice)
{
    post(base() + "/channels/create", QJsonObject{ { "name", name.trimmed() }, { "voice", choice } }, tr("The channel could not be made."));
}

void Pools::setChannelVoice(const QString &channelId, const QString &choice)
{
    post(base() + QStringLiteral("/channels/%1/voice").arg(channelId), QJsonObject{ { "voice", choice } }, tr("The voice server could not be changed."));
}

void Pools::joinVoice(const QString &channelId)
{
    if (current_.isEmpty())
        return;
    api_->post(base() + QStringLiteral("/channels/%1/voice/join").arg(channelId), QJsonObject{}, [this](int status, const QJsonDocument &doc) {
        if (status == 200) {
            emit voiceJoined(doc.object().value("voice").toObject());
            refresh();
            return;
        }
        const QString code = doc.object().value("error").toString();
        emit failed(code == QLatin1String("no_server")     ? tr("No voice server is listed for that channel. Add a Lagoon with voice, or change its server.")
                    : code == QLatin1String("unreachable") ? tr("No voice server for that channel answered.")
                    : code == QLatin1String("full")        ? tr("That voice channel is full.")
                    : code == QLatin1String("busy")        ? tr("You are in a call. Hang up first.")
                    : code == QLatin1String("no_calls")    ? tr("This Puddle was built without calls, so it can't join voice channels.")
                                                           : tr("The voice channel could not be joined."));
    });
}

void Pools::rebuildMembers()
{
    const QString me = myId();
    QList<QJsonObject> items;
    for (const QJsonValue &v : info_.value("members").toArray()) {
        QJsonObject m = v.toObject();
        const QString id = m.value("id").toString();
        const bool mine = id == me;
        m.insert("isMe", mine);
        m.insert("name", mine ? tr("You") : nameOf(id));
        const int rank = m.value("banned").toBool() ? 3 : m.value("founder").toBool() ? 0 : m.value("auth").toBool() ? 1 : 2;
        m.insert("rank", rank);
        m.insert("group", rank == 0 ? tr("Founders") : rank == 1 ? tr("Admins") : rank == 2 ? tr("Members") : tr("Banned"));
        items << m;
    }
    std::sort(items.begin(), items.end(), [](const QJsonObject &a, const QJsonObject &b) {
        if (a.value("rank") != b.value("rank"))
            return a.value("rank").toInt() < b.value("rank").toInt();
        const int by = a.value("name").toString().compare(b.value("name").toString(), Qt::CaseInsensitive);
        return by != 0 ? by < 0 : a.value("id").toString() < b.value("id").toString();
    });
    members_.setItems(items);
}

static QString orderOf(const QJsonObject &m)
{
    return QStringLiteral("%1/%2").arg(qint64(m.value("ts").toDouble()), 20, 10, QLatin1Char('0')).arg(m.value("id").toString());
}

// A page of messages came: the newest ones, or some from before. Among the newest, what we held from that time on and it
// no longer has was deleted.
void Pools::take(const QJsonArray &page, bool newest)
{
    if (newest) {
        if (page.size() < 100)
            have_.clear(); // the whole channel
        else
            for (auto it = have_.lowerBound(orderOf(page.first().toObject())); it != have_.end();)
                it = have_.erase(it);
    }
    for (const QJsonValue &v : page)
        have_.insert(orderOf(v.toObject()), v.toObject());
    rebuild();
}

void Pools::rebuild()
{
    const QString me = myId();
    QList<QJsonObject> items;
    QString lastAuthor;
    qint64 lastTs = 0;
    for (const QJsonObject &m : std::as_const(have_)) {
        const QString id = m.value("id").toString(), author = m.value("sender").toString();
        const qint64 ts = qint64(m.value("ts").toDouble());
        const bool day = lastTs == 0 || QDateTime::fromMSecsSinceEpoch(ts).date() != QDateTime::fromMSecsSinceEpoch(lastTs).date();
        QJsonArray files;
        for (const QJsonValue &v : m.value("files").toArray()) {
            const QJsonObject f = v.toObject();
            const QString blob = f.value("blob").toString(), file = files_.value(current_ + '/' + blob);
            QJsonObject o{ { "name", f.value("name") }, { "mime", f.value("mime") }, { "size", f.value("size") },
                           { "id", file.isEmpty() ? blob : file },
                           { "state", !file.isEmpty() ? QStringLiteral("available")
                                      : wanted_.contains(id + '/' + blob) ? QStringLiteral("downloading") : QStringLiteral("waiting") } };
            files << o;
        }
        items << QJsonObject{ { "id", id }, { "author", author }, { "name", nameOf(author) }, { "avatar", QString() },
                              { "text", m.value("body").toString() }, { "files", files }, { "ts", double(ts) }, { "mine", author == me },
                              { "locked", m.value("locked").toBool() }, { "dayStart", day },
                              { "grouped", !day && author == lastAuthor && ts - lastTs < 5 * 60 * 1000 } };
        lastAuthor = author;
        lastTs = ts;
    }
    messages_.setItems(items);
}

void Pools::refreshMessages()
{
    if (current_.isEmpty() || channel_.isEmpty() || myId().isEmpty())
        return;
    const QString pool = current_, channel = channel_;
    api_->get(base() + QStringLiteral("/channels/%1/messages").arg(channel), [this, pool, channel](int status, const QJsonDocument &doc) {
        if (status != 200 || pool != current_ || channel != channel_)
            return;
        const QJsonArray page = doc.object().value("messages").toArray();
        const bool first = have_.isEmpty();
        take(page, true);
        if (first && hasOlder_ != (page.size() >= 100)) {
            hasOlder_ = page.size() >= 100;
            emit hasOlderChanged();
        }
        // pictures and what we sent come by themselves, and what was asked for is asked after until it is here
        for (const QJsonObject &m : std::as_const(have_))
            for (const QJsonValue &v : m.value("files").toArray()) {
                const QJsonObject f = v.toObject();
                const QString id = m.value("id").toString(), blob = f.value("blob").toString();
                if (!files_.contains(current_ + '/' + blob) &&
                    (wanted_.contains(id + '/' + blob) || f.value("mime").toString().startsWith(QLatin1String("image/")) ||
                     (f.value("here").toBool() && m.value("sender").toString() == myId())))
                    fetchFile(id, blob);
            }
    });
}

void Pools::loadOlder()
{
    if (!hasOlder_ || loadingOlder_ || have_.isEmpty())
        return;
    loadingOlder_ = true;
    const QString pool = current_, channel = channel_, oldest = have_.first().value("id").toString();
    api_->get(base() + QStringLiteral("/channels/%1/messages/before/%2").arg(channel, oldest), [this, pool, channel](int status, const QJsonDocument &doc) {
        loadingOlder_ = false;
        if (status != 200 || pool != current_ || channel != channel_)
            return;
        const QJsonArray page = doc.object().value("messages").toArray();
        if (page.size() < 100) {
            hasOlder_ = false;
            emit hasOlderChanged();
        }
        take(page, false);
    });
}

void Pools::fetchFile(const QString &messageId, const QString &blob)
{
    const QString pool = current_, key = pool + '/' + blob;
    if (pool.isEmpty() || files_.contains(key))
        return;
    wanted_.insert(messageId + '/' + blob);
    api_->post(base() + QStringLiteral("/files/fetch"), QJsonObject{ { "message", messageId }, { "blob", blob } },
               [this, pool, key, messageId, blob](int status, const QJsonDocument &doc) {
                   const QJsonObject o = doc.object();
                   if (status == 200 && o.value("state").toString() == QLatin1String("fetching"))
                       return; // asked again with the next refresh
                   wanted_.remove(messageId + '/' + blob);
                   if (status == 200)
                       files_.insert(key, o.value("file").toString());
                   else
                       emit failed(tr("The file could not be fetched."));
                   if (pool == current_)
                       rebuild();
               });
    rebuild();
}

void Pools::forgetMessages()
{
    have_.clear();
    wanted_.clear();
    messages_.clear();
    loadingOlder_ = false;
    if (hasOlder_) {
        hasOlder_ = false;
        emit hasOlderChanged();
    }
}

void Pools::open(const QString &poolId)
{
    if (poolId == current_)
        return;
    current_ = poolId;
    info_ = {};
    channel_.clear();
    channelName_.clear();
    channels_.clear();
    members_.clear();
    forgetMessages();
    emit currentChanged();
    emit infoChanged();
    emit channelChanged();
    refresh();
}

void Pools::close()
{
    open(QString());
}

void Pools::openChannel(const QString &channelId)
{
    if (channelId == channel_)
        return;
    channel_ = channelId;
    channelName_.clear();
    for (const QJsonObject &c : channels_.items())
        if (c.value("id").toString() == channelId)
            channelName_ = c.value("name").toString();
    if (!channelId.isEmpty())
        channelOf_.insert(current_, channelId);
    forgetMessages();
    emit channelChanged();
    refreshMessages();
}

/* why nothing came of it: no answer, or (404, the route unknown) a Puddle elsewhere that is older than this app */
QString Pools::unavailable(int status)
{
    return status == 0 ? tr("Can't reach your Puddle.")
                       : tr("Your Puddle is an older version, without Pools. Update it, then try again.");
}

void Pools::create(const QString &name)
{
    api_->post(QStringLiteral("/api/v1/pools/create"), QJsonObject{ { "name", name.trimmed() } }, [this](int status, const QJsonDocument &doc) {
        if (status != 200) {
            emit joinFailed(status == 0 || status == 404
                                ? unavailable(status)
                                : tr("The Pool could not be made: your Puddle said %1 (%2).")
                                      .arg(doc.object().value("error").toString(tr("no")))
                                      .arg(status));
            return;
        }
        refreshList();
        emit joined(doc.object().value("id").toString());
    });
}

void Pools::resolve(const QString &address, const QString &passphrase)
{
    if (joining_)
        return;
    joining_ = true;
    emit joiningChanged();
    api_->post(QStringLiteral("/api/v1/invites/resolve"), QJsonObject{ { "address", address.trimmed() }, { "passphrase", passphrase.trimmed() } },
               [this](int status, const QJsonDocument &doc) {
                   joining_ = false;
                   emit joiningChanged();
                   const QString code = doc.object().value("error").toString();
                   if (status == 200) {
                       emit resolved(doc.object().value("link").toString());
                       return;
                   }
                   emit joinFailed(status == 0 || status == 404                ? unavailable(status)
                                   : code == QLatin1String("bad_address")      ? tr("That isn't an address. Give it as host or host:port.")
                                   : code == QLatin1String("unreachable")      ? tr("Nothing answered at that address.")
                                   : code == QLatin1String("wrong_passphrase") ? tr("That passphrase or code didn't work there. Check it and the address.")
                                                                               : tr("Your Puddle couldn't check that."));
               });
}

void Pools::join(const QString &link)
{
    if (joining_)
        return;
    joining_ = true;
    emit joiningChanged();
    api_->post(QStringLiteral("/api/v1/pools/join"), QJsonObject{ { "link", link.trimmed() } }, [this](int status, const QJsonDocument &doc) {
        joining_ = false;
        emit joiningChanged();
        const QString code = doc.object().value("error").toString();
        if (status == 200) {
            refreshList();
            emit joined(doc.object().value("id").toString());
            return;
        }
        emit joinFailed(status == 0 || status == 404                  ? unavailable(status)
                        : code == QLatin1String("bad_link")           ? tr("That isn't a Pool invite. Paste all of it.")
                        : code == QLatin1String("unreachable")        ? tr("Nobody seeding that Pool can be reached right now.")
                        : code == QLatin1String("already_joined")     ? tr("You are already in this Pool.")
                                                                      : tr("That invite doesn't work any more. Ask for a new one."));
    });
}

void Pools::post(const QString &path, const QJsonObject &body, const QString &failure)
{
    api_->post(path, body, [this, failure](int status, const QJsonDocument &) {
        if (status < 200 || status > 204)
            emit failed(failure);
        refresh();
    });
}

void Pools::leave()
{
    if (current_.isEmpty())
        return;
    api_->post(base() + "/leave", QJsonObject{}, [this](int status, const QJsonDocument &doc) {
        if (status == 204) {
            close();
            refreshList();
        } else {
            emit failed(doc.object().value("error").toString() == QLatin1String("last_founder")
                            ? tr("You are its only founder. Make someone else a founder first.")
                            : tr("The Pool could not be left."));
        }
    });
}

void Pools::invite()
{
    api_->post(base() + "/invite", QJsonObject{}, [this](int status, const QJsonDocument &doc) {
        if (status == 200)
            emit inviteMade(doc.object().value("link").toString());
        else
            emit failed(tr("To invite people, you need to be an admin of the Pool, with seeding on."));
    });
}

void Pools::setPassphrase(const QString &passphrase)
{
    post(base() + "/passphrase", QJsonObject{ { "passphrase", passphrase.trimmed() } }, tr("The passphrase could not be changed."));
}

void Pools::makeCode()
{
    api_->post(base() + "/passphrase", QJsonObject{ { "generate", true } }, [this](int status, const QJsonDocument &doc) {
        if (status == 200)
            emit codeMade(doc.object().value("code").toString());
        else
            emit failed(tr("Only an admin who is seeding the Pool can make a code."));
    });
}

void Pools::setSeeding(bool on, const QString &address)
{
    QJsonObject body{ { "on", on } };
    if (on && !address.trimmed().isEmpty())
        body.insert("address", address.trimmed());
    api_->post(base() + "/seed", body, [this](int status, const QJsonDocument &doc) {
        const QString code = doc.object().value("error").toString();
        if (code == QLatin1String("no_address"))
            emit needAddress();
        else if (code == QLatin1String("bad_address"))
            emit failed(tr("That isn't an address. Give it as host:port."));
        else if (status != 204)
            emit failed(tr("Seeding could not be changed."));
        refresh();
    });
}

void Pools::setKeepFiles(bool on)
{
    post(base() + "/keep_files", QJsonObject{ { "on", on } }, tr("That could not be changed."));
}

void Pools::createChannel(const QString &name)
{
    post(base() + "/channels/create", QJsonObject{ { "name", name.trimmed() } }, tr("The channel could not be made."));
}

void Pools::rename(const QString &name)
{
    post(base() + "/rename", QJsonObject{ { "name", name.trimmed() } }, tr("The name could not be changed."));
}

void Pools::memberAct(const QString &memberId, const QString &what)
{
    post(base() + QStringLiteral("/members/%1/%2").arg(memberId, what), QJsonObject{}, tr("You can't do that to them."));
}

QString Pools::sendPath() const
{
    return channel_.isEmpty() ? QString() : base() + QStringLiteral("/channels/%1/send").arg(channel_);
}

void Pools::send(const QString &text)
{
    if (sendPath().isEmpty() || text.trimmed().isEmpty())
        return;
    api_->post(sendPath(), QJsonObject{ { "body", text.trimmed() } }, [this](int status, const QJsonDocument &) {
        if (status != 200)
            emit failed(tr("The message could not be sent."));
        refresh();
    });
}

void Pools::deleteMessage(const QString &messageId)
{
    post(base() + QStringLiteral("/channels/%1/delete_message").arg(channel_), QJsonObject{ { "message", messageId } },
         tr("The message could not be deleted."));
}
