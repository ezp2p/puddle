#pragma once

#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QStringList>
#include <QVariantList>
#include <QObject>
#include <QSet>
#include <QTimer>
#include <functional>

#include "apiclient.h"
#include "jsonlistmodel.h"

// The Pools the owner is in (ezp2p/puddle#64), for the rail, and the one that is open: its channels and members, and the
// messages of the open channel. Read from the owner API (/api/v1/pools), which answers from what our Puddle holds of each
// Pool. It has no version number to ask after, so what is open is read again every second and a half.
/* What a voice channel may be set to, for these servers ({id, address, location}): [{value, label}] */
QVariantList voiceServerChoices(const QJsonArray &servers, const QString &chosen);

class Pools : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject *list READ list CONSTANT)         // the rail: id, name, member, auth, seeding
    // of the open Pool: id, name, kind (text, voice), voice (a voice channel's choice of server), people (in it: id, name, muted, deafened)
    Q_PROPERTY(QObject *channels READ channels CONSTANT)
    Q_PROPERTY(QVariantList voiceServers READ voiceServers NOTIFY infoChanged) // listed in the open Pool: id, address, location
    Q_PROPERTY(QObject *members READ members CONSTANT)   // of the open Pool: id, name, isMe, founder, auth, banned, seeding, group
    // the open channel, oldest first: id, author, name, avatar, text, files, ts, mine, locked, grouped, dayStart
    Q_PROPERTY(QObject *messages READ messages CONSTANT)
    Q_PROPERTY(QString current READ current NOTIFY currentChanged) // the open Pool's id, "" for none
    Q_PROPERTY(QString currentName READ currentName NOTIFY infoChanged)
    Q_PROPERTY(QString myId READ myId NOTIFY infoChanged)
    Q_PROPERTY(bool isMember READ isMember NOTIFY infoChanged)
    Q_PROPERTY(bool isAuth READ isAuth NOTIFY infoChanged)       // we administer it
    Q_PROPERTY(bool isFounder READ isFounder NOTIFY infoChanged)
    Q_PROPERTY(bool seeding READ seeding NOTIFY infoChanged)
    Q_PROPERTY(bool keepFiles READ keepFiles NOTIFY infoChanged)
    Q_PROPERTY(bool hasPassphrase READ hasPassphrase NOTIFY infoChanged) // one lets people in (spec/15)
    Q_PROPERTY(QString channel READ channel NOTIFY channelChanged)
    Q_PROPERTY(QString channelName READ channelName NOTIFY channelChanged)
    Q_PROPERTY(bool hasOlder READ hasOlder NOTIFY hasOlderChanged)
    Q_PROPERTY(bool joining READ joining NOTIFY joiningChanged)
public:
    explicit Pools(ApiClient *api, QObject *parent = nullptr);

    QObject *list() { return &list_; }
    QObject *channels() { return &channels_; }
    QObject *members() { return &members_; }
    QObject *messages() { return &messages_; }
    QVariantList voiceServers() const { return info_.value("voice_servers").toArray().toVariantList(); }
    // what a voice channel can be given: [{value, label}], "" for any server; `chosen` is offered even if none matches it now
    Q_INVOKABLE QVariantList voiceChoices(const QString &chosen = QString()) const;
    QString voiceChannelName(const QString &pool, const QString &channel) const { return voiceNames_.value(pool).value(channel); }
    QString poolName(const QString &pool) const;
    QStringList voicePeople(const QString &pool, const QString &channel) const; // who is in a voice room, by id
    void setVoicePool(const QString &pool) { voicePool_ = pool; }              // the one we are talking in: asked after too
    QString current() const { return current_; }
    QString currentName() const { return info_.value("name").toString(); }
    QString myId() const { return info_.value("me").toString(); }
    bool isMember() const { return info_.value("member").toBool(); }
    bool isAuth() const { return info_.value("auth").toBool(); }
    bool isFounder() const { return info_.value("founders").toArray().contains(myId()); }
    bool seeding() const { return info_.value("seeding").toBool(); }
    bool keepFiles() const { return info_.value("keep_files").toBool(); }
    bool hasPassphrase() const { return info_.value("passphrase").toBool(); }
    QString channel() const { return channel_; }
    QString channelName() const { return channelName_; }
    bool hasOlder() const { return hasOlder_; }
    bool joining() const { return joining_; }
    static QString unavailable(int status);

    // how someone is named: what the owner's chats know them as (a Pool itself carries no profiles)
    void setNameOf(std::function<QString(const QString &)> f) { nameOf_ = std::move(f); }
    void start() { timer_.start(); refresh(); }
    void stop() { timer_.stop(); }
    void setInterval(int ms) { timer_.setInterval(ms); }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE void open(const QString &poolId);
    Q_INVOKABLE void openChannel(const QString &channelId);
    Q_INVOKABLE void close();
    Q_INVOKABLE void create(const QString &name); // joined(id) once made
    Q_INVOKABLE void join(const QString &link);   // joined(id), or joinFailed(why)
    // resolved(link): the pool:// or pond:// invite behind them; or joinFailed(why)
    Q_INVOKABLE void resolve(const QString &address, const QString &passphrase);
    Q_INVOKABLE void setPassphrase(const QString &passphrase); // "" takes it (and unused codes) away
    Q_INVOKABLE void makeCode();                               // codeMade(code), good once
    Q_INVOKABLE void leave();
    Q_INVOKABLE void invite();                    // inviteMade(link); needs us to seed
    Q_INVOKABLE void setSeeding(bool on, const QString &address = QString()); // needAddress() when we have none to give
    Q_INVOKABLE void setKeepFiles(bool on);
    Q_INVOKABLE void createChannel(const QString &name);
    Q_INVOKABLE void createVoiceChannel(const QString &name, const QString &choice); // "": any voice server
    Q_INVOKABLE void setChannelVoice(const QString &channelId, const QString &choice);
    Q_INVOKABLE void joinVoice(const QString &channelId); // in the open Pool; voiceJoined(), or failed()
    Q_INVOKABLE void rename(const QString &name);
    // `what`: remove, ban, unban, add_auth, remove_auth, add_founder
    Q_INVOKABLE void memberAct(const QString &memberId, const QString &what);
    Q_INVOKABLE void send(const QString &text);
    Q_INVOKABLE QString sendPath() const; // the open channel's send route (for sending files)
    Q_INVOKABLE void deleteMessage(const QString &messageId);
    Q_INVOKABLE void loadOlder();
    Q_INVOKABLE void fetchFile(const QString &messageId, const QString &blob);
    Q_INVOKABLE QString nameOf(const QString &memberId) const;

signals:
    void currentChanged();
    void infoChanged();
    void channelChanged();
    void hasOlderChanged();
    void joiningChanged();
    void joined(const QString &poolId);
    void joinFailed(const QString &why);
    void inviteMade(const QString &link);
    void codeMade(const QString &code);
    void resolved(const QString &link);
    void needAddress();
    void failed(const QString &what);
    void voiceRoomsChanged();
    void voiceJoined(const QJsonObject &voice);

private:
    QString base() const; // "/api/v1/pools/<current>"
    void post(const QString &path, const QJsonObject &body, const QString &failure);
    void refreshList();
    void refreshInfo();
    void refreshMessages();
    void refreshVoice(const QString &pool);
    void rebuildChannels();
    void take(const QJsonArray &page, bool newest);
    void rebuild();
    void rebuildMembers();
    void forgetMessages();

    ApiClient *api_;
    JsonListModel list_, channels_, members_, messages_;
    QTimer timer_;
    std::function<QString(const QString &)> nameOf_;
    QString current_, channel_, channelName_;
    QJsonObject info_;
    QMap<QString, QJsonObject> have_;    // the channel's messages as they came, by (time, id)
    QHash<QString, QString> files_;      // "pool/blob" -> the file's id among our own, once fetched
    QSet<QString> wanted_;               // "message/blob" being fetched
    bool hasOlder_ = false, joining_ = false, loadingOlder_ = false;
    QHash<QString, QString> channelOf_;  // the channel last open in each Pool
    QString voicePool_;
    QHash<QString, QHash<QString, QString>> voiceNames_; // pool -> voice channel -> name, of those we have looked at
    QHash<QString, QJsonObject> voiceRooms_;             // pool -> GET voice: channel -> {server, here}
};
