#pragma once

#include <QHash>
#include <QObject>
#include <QSet>
#include <QThreadPool>
#include <functional>
#include <QTimer>
#include <memory>

#include "apiclient.h"
#include "jsonlistmodel.h"
#include "callmodel.h"
#include "ponds.h"
#include "pools.h"

// What the window shows, kept fresh from the owner API of our own Puddle: the people (friends and requests), the
// conversations with their unread counts, and the messages of the chat that is open. All of it is read over the
// API, so the same code serves a Puddle running elsewhere.
class Chats : public QObject {
    Q_OBJECT
    Q_PROPERTY(QObject *people READ people CONSTANT)               // every stream: roles below
    Q_PROPERTY(QObject *conversations READ conversations CONSTANT)  // newest first
    Q_PROPERTY(QObject *sidebar READ sidebar CONSTANT)              // the one list: what is waiting for an answer, then every friend and group (see rebuildSidebar)
    Q_PROPERTY(QObject *messages READ messages CONSTANT)            // the open chat, oldest first
    Q_PROPERTY(QObject *blocked READ blocked CONSTANT)              // people we blocked: user, name, avatar, created_at
    Q_PROPERTY(QObject *dmBlocks READ dmBlocks CONSTANT)            // people whose direct messages through Ponds we drop: user, name, avatar, created_at
    Q_PROPERTY(QObject *groupInvites READ groupInvites CONSTANT)    // invitations to groups waiting for an answer
    Q_PROPERTY(QObject *members READ members CONSTANT)              // the open group's members: id, name, avatar, color, state, isMe, friend,
                                                                    // canRemove, votes, votesNeeded, voted
    Q_PROPERTY(bool currentIsGroup READ currentIsGroup NOTIFY currentChanged)
    Q_PROPERTY(bool currentIsPondDm READ currentIsPondDm NOTIFY currentChanged)  // with a member of a Pond, through it (docs/pond-dms.md)
    // the open conversation through a Pond: pond, pondName, member, closed ("left", "not_accepted", "dms_off" or ""), offer (their
    // friend link, "" for none), offered, blocked (their direct messages), friend; {} for any other
    Q_PROPERTY(QVariantMap currentPondDm READ currentPondDm NOTIFY currentInfoChanged)
    Q_PROPERTY(int incomingGroupInvites READ incomingGroupInvites NOTIFY groupInvitesChanged)
    Q_PROPERTY(QObject *profiles READ profiles CONSTANT)            // our own profiles: id, display_name, avatar, default
    Q_PROPERTY(QString myName READ myName NOTIFY profilesChanged)   // the default profile's display name
    Q_PROPERTY(QString myAvatar READ myAvatar NOTIFY profilesChanged)
    Q_PROPERTY(QString current READ current NOTIFY currentChanged)  // the user id of the open chat, "" for none
    Q_PROPERTY(int unreadTotal READ unreadTotal NOTIFY unreadTotalChanged)
    Q_PROPERTY(int incomingRequests READ incomingRequests NOTIFY incomingRequestsChanged)
    Q_PROPERTY(int friendCount READ friendCount NOTIFY peopleCountsChanged)
    Q_PROPERTY(int pendingCount READ pendingCount NOTIFY peopleCountsChanged)
    Q_PROPERTY(QString currentName READ currentName NOTIFY currentInfoChanged)
    Q_PROPERTY(QString currentAvatar READ currentAvatar NOTIFY currentInfoChanged)
    Q_PROPERTY(QString currentColor READ currentColor NOTIFY currentInfoChanged)
    Q_PROPERTY(QString currentState READ currentState NOTIFY currentInfoChanged)   // stream state of the open chat
    Q_PROPERTY(bool hasOlder READ hasOlder NOTIFY hasOlderChanged)                 // more history than is loaded
    Q_PROPERTY(bool attentive READ attentive WRITE setAttentive NOTIFY attentiveChanged) // someone is looking at the window
    Q_PROPERTY(bool connected READ connected NOTIFY connectedChanged)
    // Phones paired with this Puddle (the desktop app only: a phone may not manage them): id, name, state, check, created_at, last_seen
    Q_PROPERTY(QObject *devices READ devices CONSTANT)
    Q_PROPERTY(int pendingDevices READ pendingDevices NOTIFY devicesChanged)    // waiting for the owner to accept them
    Q_PROPERTY(QString pairingLink READ pairingLink NOTIFY pairingChanged)       // the one-time link for a phone, "" if none is open
    // this Puddle's Levee (docs/levee.md): joined to one, where, attached to it now, and why joining didn't work
    Q_PROPERTY(bool leveeJoined READ leveeJoined NOTIFY leveeChanged)
    Q_PROPERTY(QString leveeAddress READ leveeAddress NOTIFY leveeChanged)
    Q_PROPERTY(bool leveeAttached READ leveeAttached NOTIFY leveeChanged)
    Q_PROPERTY(bool leveeBusy READ leveeBusy NOTIFY leveeChanged)
    Q_PROPERTY(QString leveeError READ leveeError NOTIFY leveeChanged)
    Q_PROPERTY(bool leveeCalls READ leveeCalls NOTIFY leveeChanged)                     // it has a relay for calls
    Q_PROPERTY(bool leveePondVoiceDirect READ leveePondVoiceDirect NOTIFY leveeChanged) // Pond voice skips the relay (the owner's choice)
    // the owner's Levees that seed, carry voice or keep backups (the wiki's protocol/lagoon), each with every Pool we are
    // in: [{id, address, checked, reachable, used, free (bytes), seeds, voice, location, offersStore, store, lastBackup (ms), offersCopy, copy, copyDays, lastCopy (ms), copyFailed,
    // backupFailed, offersRelay, relaying, pools: [{id, name, assigned, may, events, files, filesHere}]}]
    Q_PROPERTY(QVariantList leveeNodes READ leveeNodes NOTIFY nodesChanged)
    Q_PROPERTY(QVariantList foundedPools READ foundedPools NOTIFY nodesChanged) // [{id, name, members}]: may members add Levees
    Q_PROPERTY(bool nodeBusy READ nodeBusy NOTIFY nodesChanged)
    Q_PROPERTY(QString nodeError READ nodeError NOTIFY nodesChanged)
    // what the Levee gave up on before this Puddle came back (docs/levee.md, "Given up"): [{from, name, received}], oldest first
    Q_PROPERTY(QVariantList leveeDropped READ leveeDropped NOTIFY leveeChanged)
    Q_PROPERTY(qint64 pairingExpires READ pairingExpires NOTIFY pairingChanged)  // UTC ms
    Q_PROPERTY(QString problem READ problem NOTIFY connectedChanged)             // a phone: why the Puddle's answers are not believed, "" if they are
    Q_PROPERTY(QObject *ponds READ ponds CONSTANT)                  // the Ponds we are in, and the one that is open (ponds.h)
    Q_PROPERTY(QObject *pools READ pools CONSTANT)                  // the Pools we are in, and the one that is open (pools.h)
    Q_PROPERTY(QObject *calls READ calls CONSTANT)                  // the call going on (callmodel.h)
public:
    explicit Chats(QObject *parent = nullptr);

    QObject *people() { return &people_; }
    QObject *conversations() { return &conversations_; }
    QObject *sidebar() { return &sidebar_; }
    QObject *messages() { return &messages_; }
    QObject *blocked() { return &blocked_; }
    QObject *dmBlocks() { return &dmBlocks_; }
    QObject *groupInvites() { return &invites_; }
    QObject *members() { return &members_; }
    bool currentIsGroup() const { return currentKind_ == QLatin1String("group"); }
    bool currentIsPondDm() const { return currentKind_ == QLatin1String("pond_dm"); }
    QVariantMap currentPondDm() const;
    int incomingGroupInvites() const { return groupInviteCount_; }
    void setSelf(const QString &id) { self_ = id; } // our own user id, so "you" can be said of what we did
    // The Puddle runs in this process: a picked file is handed to it open (puddle_server_take_file: cloned into its data
    // folder, never read again) instead of uploaded through the API. `fn` runs on `pool`; returns 0 with the file's id,
    // -2 if it is too large, -1. Unset (a phone client, or before the Puddle starts): files are uploaded.
    using TakeFile = std::function<int(int fd, char id[65])>;
    void setTakeFile(TakeFile fn, QThreadPool *pool) { takeFile_ = std::move(fn); takePool_ = pool; }
    QObject *profiles() { return &profiles_; }

    // ---- the owner's profiles (docs/profiles.md), kept by the Puddle wherever it runs, so the same here and on a phone ----
    // One profile as the Puddle gave it (display_name, pronouns, blurb, about, color, avatar, banner, background, links,
    // places), pictures as their hashes; {} if there is none.
    // a message's markdown (app/markdown.h): as rich text, or "" to show it as written; and its words alone, for one line
    Q_INVOKABLE QString formatted(const QString &body, const QString &code, const QString &bar, const QString &spoiler,
                                  const QVariantList &revealed) const;
    Q_INVOKABLE QString plainText(const QString &body) const;
    Q_INVOKABLE QVariantMap profile(const QString &id) const;
    // Make one (`isNew`, with `id`) or change one: `fields` as the API takes them, a null clearing one. profileSaved says how.
    Q_INVOKABLE void saveProfile(const QString &id, const QVariantMap &fields, bool isNew);
    Q_INVOKABLE void deleteProfile(const QString &id);
    // Send a picture to the Puddle for a profile (png, jpg, gif or webp, up to 25 MiB): pictureUploaded(slot, hash, error).
    // `slot` is the caller's own name for it ("avatar", "banner"...), handed back.
    Q_INVOKABLE void uploadPicture(const QUrl &file, const QString &slot);
    // A free id for a new profile, from its name: "Work Stuff" gives "work-stuff" (or "work-stuff-2"...).
    Q_INVOKABLE QString profileIdFor(const QString &name) const;
    QString myName() const { return myName_; }
    QString myLink() const { return myLink_; } // where others find this Puddle, as it says ("" until known)
    QString problem() const { return api_.lastProblem(); }
    QObject *devices() { return &devices_; }
    int pendingDevices() const { return pendingDevices_; }
    QString pairingLink() const { return pairingLink_; }
    bool leveeJoined() const { return levee_.value("joined").toBool(); }
    QString leveeAddress() const { return levee_.value("address").toString(); }
    bool leveeAttached() const { return levee_.value("attached").toBool(); }
    bool leveeBusy() const { return leveeBusy_; }
    QString leveeError() const { return leveeError_; }
    QVariantList leveeNodes() const;
    QVariantList foundedPools() const;
    Q_INVOKABLE void allowPoolNodes(const QString &pool, bool members);
    bool nodeBusy() const { return nodeBusy_; }
    QString nodeError() const { return nodeError_; }
    // Settings, Your Levees: ask again (also each Levee how it is), add one by its link, give one up (`force`: even if it
    // can't be reached), put it on a Pool or take it off, and choose whether it keeps backups or relays for us.
    Q_INVOKABLE void refreshNodes();
    Q_INVOKABLE void addNode(const QString &link);
    Q_INVOKABLE void removeNode(const QString &id, bool force = false);
    Q_INVOKABLE void assignNode(const QString &id, const QString &pool);
    Q_INVOKABLE void unassignNode(const QString &id, const QString &pool);
    Q_INVOKABLE void storeOnNode(const QString &id, bool store);
    Q_INVOKABLE void copyOnNode(const QString &id, bool copy);
    Q_INVOKABLE void copyDaysOnNode(const QString &id, int days); // 0: all of it
    Q_INVOKABLE void relayThroughNode(const QString &id, bool on);
    Q_INVOKABLE void backupToNode(const QString &id);
    bool leveeCalls() const { return levee_.value("calls").toBool(); }
    bool leveePondVoiceDirect() const { return levee_.value("pond_voice_direct").toBool(); }
    QVariantList leveeDropped() const;
    qint64 pairingExpires() const { return pairingExpires_; }

    // A phone: talk to its Puddle as the paired device whose key this is (docs/identity.md, "Devices").
    bool attachDevice(const QUrl &base, const QString &puddleId, const QByteArray &puddleKey, const QByteArray &deviceSeed);

    // The desktop app: let a phone in.
    Q_INVOKABLE void startPairing();
    Q_INVOKABLE void stopPairing();
    Q_INVOKABLE void acceptDevice(const QString &id);
    Q_INVOKABLE void acceptOwnDevice(const QString &id); // one of the owner's own Puddles: it is given the identity
    Q_INVOKABLE void declineDevice(const QString &id);
    Q_INVOKABLE void revokeDevice(const QString &id);
    Q_INVOKABLE void allowUnlock(const QString &id, bool allow); // may this phone unlock the Puddle when it starts locked?

    // The desktop app: put this Puddle behind a Levee, with the levee:// link its operator made, or take it out.
    Q_INVOKABLE void joinLevee(const QString &link);
    Q_INVOKABLE void leaveLevee();
    Q_INVOKABLE void setLeveePondVoiceDirect(bool direct);
    Q_INVOKABLE void clearLeveeDropped(); // the owner has seen what the Levee gave up on
    QString myAvatar() const { return myAvatar_; }
    QString current() const { return current_; }
    int friendCount() const { return friends_; }
    int pendingCount() const { return pending_; }
    QString currentName() const { return curName_; }
    QString currentAvatar() const { return curAvatar_; }
    QString currentColor() const { return curColor_; }
    QString currentState() const { return curState_; }
    bool hasOlder() const { return hasOlder_; }
    bool attentive() const { return attentive_; }
    void setAttentive(bool a);
    int unreadTotal() const { return unreadTotal_; }
    int incomingRequests() const { return incomingRequests_; }
    bool connected() const { return connected_; }
    ApiClient *api() { return &api_; }
    QObject *ponds() { return &ponds_; }
    QObject *pools() { return &pools_; }
    Ponds *pondList() { return &ponds_; }
    QObject *calls() { return &calls_; }
    Calls *callModel() { return &calls_; }

    // Start talking to the Puddle at `base`, reading its token and certificate from the files (for tests: the app reads the
    // token through the Puddle's storage, puddle_auth_read_token, and gives it to attachWithToken).
    bool attach(const QUrl &base, const QString &tokenFile, const QString &certFile);
    bool attachWithToken(const QUrl &base, const QByteArray &token, const QString &certFile);
    void setInterval(int ms) { timer_.setInterval(ms); }
    // Ask the Puddle nothing more (the app is going away), or start asking again. A phone's call ends with it: its Puddle
    // ends a call whose phone has gone quiet.
    void pause() { timer_.stop(); ponds_.stop(); pools_.stop(); calls_.stop(); }
    void resume() { timer_.start(); ponds_.start(); pools_.start(); calls_.start(); }
    bool peopleLoaded() const { return peopleLoaded_; } // the first list has come: requests after this are new
    void setPageSize(int n) { pageSize_ = n; } // how many of a list to ask for at a time (for tests; the Puddle caps it at 100 or 200)

    // Fetch everything now (also runs on a timer).
    Q_INVOKABLE void refresh();

    Q_INVOKABLE void open(const QString &id, const QString &kind = QStringLiteral("dm")); // show this chat ("dm" with a person, "group") and mark it read
    Q_INVOKABLE void close();
    Q_INVOKABLE void loadOlder();
    Q_INVOKABLE QString userAt(int row) const { return conversations_.at(row).value("id").toString(); }
    Q_INVOKABLE QString kindAt(int row) const { return conversations_.at(row).value("kind").toString(); }
    Q_INVOKABLE QString sidebarIdAt(int row) const { return sidebar_.at(row).value("id").toString(); }     // for stepping through the list
    Q_INVOKABLE QString sidebarKindAt(int row) const { return sidebar_.at(row).value("kind").toString(); }
    Q_INVOKABLE QVariantMap messageAt(int row) const { return messages_.at(row).toVariantMap(); }
    Q_INVOKABLE void retry();                           // try again to deliver what is stuck in the open chat
    Q_INVOKABLE void send(const QString &text, const QString &replyTo = QString());
    // A message with files, to the open chat: each of `files` ({key, path, name, mime, w?, h?, duration_ms?, preview?}) is
    // uploaded a chunk at a time (uploadProgress), then the message goes with them (filesSent), or not (filesFailed).
    // `text` may be empty.
    Q_INVOKABLE void sendFiles(const QString &text, const QString &replyTo, const QVariantList &files);
    // The same, to another place's send route (`path`, such as a Pond channel's .../messages/send), rather than the open chat.
    void sendFilesTo(const QString &path, const QString &text, const QVariantList &files);
    // ...or with `extra` as the rest of the body and `keep` (files already sent) before these: a Pond page's edit
    void sendFilesWith(const QString &path, const QVariantList &files, const QVariantMap &extra, const QVariantList &keep);
    Q_INVOKABLE void edit(const QString &messageId, const QString &text);
    Q_INVOKABLE void remove(const QString &messageId);
    // A message their Levee gave up on (docs/levee.md, "Given up"): send it again, or delete it (in a group, only the mark)
    Q_INVOKABLE void resend(const QString &messageId);
    Q_INVOKABLE void forget(const QString &messageId);

    // groups
    // Friends to pick from, for the "+" dialog. With no text, the most recent ones; with text, those with it in their name, the ones whose name
    // starts with it first, then the rest, each in order of recent activity. At most `limit`. Each is { id, name, avatar, color }.
    Q_INVOKABLE QVariantList findFriends(const QString &text, int limit) const;
    Q_INVOKABLE int friendMatches(const QString &filter) const;
    // What we know of a person we have a stream with, for their profile in the side panel: { name, blurb, about, pronouns, state, since, address }.
    // Empty if there is no such stream.
    Q_INVOKABLE QVariantMap person(const QString &userId) const; // how many friends have `filter` (any case) in their name; all of them if empty
    // Someone's card (a click on their name or picture): what is known at once (id, name, avatar, colors, isMe, friend), then
    // loadCard() asks their Puddle's profile for the place on screen (the open group, else directly) and says it with cardLoaded.
    Q_INVOKABLE QVariantMap card(const QString &userId) const;
    Q_INVOKABLE void loadCard(const QString &userId);
    Q_INVOKABLE bool isGroupMember(const QString &userId) const { for (const QJsonObject &m : members_.items()) if (m.value("id").toString() == userId) return true; return false; }
    // `profile`, in these four, is which of the owner's profiles they will see; empty: none (they see only the id)
    Q_INVOKABLE void createGroup(const QString &name, const QStringList &friends, const QString &profile = QString());
    Q_INVOKABLE void inviteToGroup(const QString &userId);   // into the open group
    Q_INVOKABLE void acceptGroup(const QString &groupId, const QString &profile = QString());
    Q_INVOKABLE void declineGroup(const QString &groupId);
    Q_INVOKABLE void leaveGroup();                           // the open one
    Q_INVOKABLE void leaveGroup(const QString &groupId);     // any group we are in (from a menu on its row)
    Q_INVOKABLE void renameGroup(const QString &name);       // the open one
    Q_INVOKABLE void renameGroup(const QString &groupId, const QString &name);
    // Take someone out of the open group: straight away if we made it or invited them (their row's canRemove), else a vote
    // (votes, votesNeeded, voted) that takes them out once more than half of the others have voted.
    Q_INVOKABLE void removeFromGroup(const QString &userId);
    Q_INVOKABLE void voteToRemove(const QString &userId);

    Q_INVOKABLE void accept(const QString &userId, const QString &profile = QString());
    Q_INVOKABLE void decline(const QString &userId);
    Q_INVOKABLE void cancel(const QString &userId);      // withdraw our own request, or end a stream we no longer want
    // ---- direct messages through a Pond (docs/pond-dms.md) ----
    Q_INVOKABLE void openPondDm(const QString &pond, const QString &member); // made if need be, then opened: pondDmOpened
    Q_INVOKABLE void befriend();          // the open one: offer to be friends
    Q_INVOKABLE void acceptFriendOffer(); // the open one: ask for a stream with the link they sent
    Q_INVOKABLE void dmBlock(const QString &userId);
    Q_INVOKABLE void dmUnblock(const QString &userId);
    Q_INVOKABLE bool isBlocked(const QString &userId) const; // the Puddle's own block: their messages are hidden in Ponds too
    Q_INVOKABLE bool isDmBlocked(const QString &userId) const { return dmBlocked_.contains(userId); }
    Q_INVOKABLE void block(const QString &userId);
    Q_INVOKABLE void unblock(const QString &userId);
    Q_INVOKABLE void request(const QString &link, const QString &note, const QString &profile = QString());

    // ---- files in messages (docs/files.md) ----
    // The file `id` (called `name`) as a file on this computer, to show or play: its URL once it is in the app's cache, else ""
    // and it is fetched from the Puddle now if the Puddle has it whole (fileProgress on the way, then fileReady).
    Q_INVOKABLE QString fileUrl(const QString &id, const QString &name);
    Q_INVOKABLE bool fileFetching(const QString &id) const { return downloading_.contains(id); }
    // Ask the Puddle to fetch a file of a message in the open chat that it did not fetch by itself, or failed to; or to stop.
    Q_INVOKABLE void fetchFile(const QString &messageId, const QString &fileId);
    Q_INVOKABLE void cancelFile(const QString &messageId, const QString &fileId);
    // Ask again for a file whose holders have sent it whole before (docs/files.md, "Asking again").
    Q_INVOKABLE void requestFile(const QString &messageId, const QString &fileId);
    // Someone asked for a file of ours again: send it to them once (yes), or not.
    Q_INVOKABLE void answerFileRequest(const QString &messageId, const QString &fileId, const QString &userId, bool yes);
    // Keep a copy where the owner says (a file: URL from a save dialog). False if it is not here yet or cannot be written.
    Q_INVOKABLE bool saveFile(const QString &id, const QString &name, const QUrl &to);
    // Open it with the system's own app for its kind.
    Q_INVOKABLE bool openFile(const QString &id, const QString &name);
    Q_INVOKABLE static QString sizeText(double bytes);   // "3.2 MB"
    void setFileCacheDir(const QString &dir) { fileCacheDir_ = dir; }

    // The picture with this hash as a file: its URL, or "" while it is being fetched (then avatarReady is emitted). One our
    // Puddle does not hold yet (a friend's or a Pond member's, still on its way) is asked for again until it is there.
    Q_INVOKABLE QString avatarFor(const QString &hash);
    // How the owner is seen in a place ("dm:<user>", "group:<id>", "pond:<id>"): the profile chosen for it, {name, avatar}, or the
    // default profile where none is. Our own picture is always the one that place sees, never just the default's.
    Q_INVOKABLE QVariantMap meIn(const QString &place) const;
    // Someone's picture as we last saw it directly (their profile for us), "" for none
    Q_INVOKABLE QString avatarOf(const QString &userId) const { return avatars_.value(userId); }
    void setCacheDir(const QString &dir) { cacheDir_ = dir; }

    // A short code derived from an id, e.g. "K7QM-2XPD", to compare with the person out loud. And the id in groups of four.
    Q_INVOKABLE void copy(const QString &text);
    Q_INVOKABLE static QString shortCode(const QString &userId);
    Q_INVOKABLE static QString grouped(const QString &userId);

    // What the person is called here: their display name, else a short form of the id.
    Q_INVOKABLE QString nameOf(const QString &userId) const;
    // How the owner appears in the open conversation, for their own messages and their row among a group's members: the
    // name on the message (`author`, if it carries one), else the profile that friend or group sees, else the first profile
    QString selfName(const QJsonValue &author = QJsonValue()) const;

signals:
    void currentChanged();
    void unreadTotalChanged();
    void incomingRequestsChanged();
    void connectedChanged();
    void devicesChanged();
    void pairingChanged();
    void leveeChanged();
    void nodesChanged();
    void nodeAdded();
    void newDevice(const QString &name); // a phone asks to be let in
    void failed(const QString &what);                    // something the owner asked for did not work
    void newIncoming(const QString &userId, int unread); // for notifications: a chat has more unread than before
    void newRequest(const QString &userId);
    void groupInvitesChanged();
    void newGroupInvite(const QString &groupId);
    void newFileRequest(const QString &userId, const QString &conversationId); // for notifications: someone asked for a file again
    void groupCreated(const QString &groupId);
    void pondDmOpened(const QString &conversationId);
    void blockedChanged();
    void groupLeft();
    void groupRemoved(const QString &name); // someone else took us out of a group, or the others voted us out
    void avatarReady(const QString &hash);
    void cardLoaded(const QString &userId, const QVariantMap &card);
    void uploadProgress(const QString &key, double fraction);
    void fileProgress(const QString &id, double fraction);
    void fileReady(const QString &id);
    void filesSent();
    void filesFailed(const QString &why);
    void profilesChanged();
    void profileSaved(const QString &id, const QString &error);
    void profileDeleted(const QString &id, const QString &error);
    void pictureUploaded(const QString &slot, const QString &hash, const QString &error);
    void currentInfoChanged();
    void hasOlderChanged();
    void attentiveChanged();
    void peopleCountsChanged();

private:
    void refreshPeople();
    void refreshConversations();
    void refreshMessages();
    void updateCurrentInfo();
    void refreshBlocked();
    void refreshDevices();
    void refreshLevee();
    void refreshGroups();
    void refreshProfiles();
    void refreshFileRequests();
    void post(const QString &path, const QJsonObject &body, const QString &failure, bool andRefresh = true);
    void setConnected(bool c);
    void markRead();
    bool notice(QJsonObject &n) const;
    void rebuildMembers();
    void rebuildSidebar();
    // GET a list that comes in pages (`next` is the offset of the following one) and hand over all of it, as one document with the same key
    void getAll(const QString &path, const QString &key, std::function<void(int, const QJsonDocument &)> done);

    ApiClient api_;
    Ponds ponds_{ &api_ };
    Pools pools_{ &api_ };
    Calls calls_{ &api_ };
    QTimer timer_;
    JsonListModel people_, conversations_, messages_, blocked_, dmBlocks_, profiles_, invites_, members_, sidebar_, devices_;
    int pendingDevices_ = 0;
    QSet<QString> knownDevices_;
    bool devicesLoaded_ = false;
    QString pairingLink_;
    qint64 pairingExpires_ = 0;
    QJsonObject levee_;
    bool leveeBusy_ = false, leveeLoading_ = false;
    QString leveeError_;
    void nodeDo(const QString &path, const QJsonObject &body, bool adding = false);
    QJsonArray nodes_, nodePools_;          // as the Puddle lists them
    QHash<QString, QJsonObject> nodeStatus_;  // id -> what GET /api/v1/levees/<id> said
    bool nodeBusy_ = false;
    QString nodeError_;
    QHash<QString, QJsonObject> groups_;   // the groups we are in or invited to, by id
    QSet<QString> invitedTo_;
    QSet<QString> leaving_; // groups we asked to leave: their going from the list is not news
    QString currentKind_ = QStringLiteral("dm"), self_;
    QSet<QString> dmBlocked_;              // whose direct messages through Ponds are dropped
    QHash<QString, QJsonObject> pondDms_; // conversations through a Pond, by id, as the Puddle said them
    int groupInviteCount_ = 0;
    bool groupsLoaded_ = false;
    QString curName_, curAvatar_, curColor_, curState_;
    bool hasOlder_ = false, attentive_ = true;
    QString myName_, myAvatar_, myLink_, cacheDir_, fileCacheDir_;
    QSet<QString> downloading_;
    QString cachedPath(const QString &id, const QString &name) const;
    QSet<QString> fetching_;
    QHash<QString, qint64> missing_;   // pictures our Puddle did not have yet -> when first asked for (ms)
    QTimer missingTimer_;              // asks for them again
    qint64 missingSlow_ = 0;           // when the slow round last went
    void askAgain();
    QString current_;
    QHash<QString, QString> names_, avatars_, colors_;
    QHash<QString, QPair<QString, QString>> places_; // a place -> the name and picture of our profile shown there
    QJsonObject myProfile_;                           // our default profile, as the Puddle gives it
    QHash<QString, QJsonObject> placeProfiles_;       // a place -> our profile shown there, whole (its colours, banner, ...)
    QString currentPlace() const;                     // the place of the open conversation, "" for none
    QHash<QString, int> unread_;
    QSet<QString> requested_;
    bool peopleLoaded_ = false, conversationsLoaded_ = false;
    int friends_ = 0, pending_ = 0;
    int unreadTotal_ = 0, incomingRequests_ = 0;
    // The open chat's history is read a page at a time (newest first; `next` is the offset of the page before) and everything read is kept, by
    // id, so scrolling back never leaves a gap however many messages arrive meanwhile. The server cuts a page short when messages are long.
    QHash<QString, QJsonObject> msgs_;      // every message read so far
    QHash<QString, QJsonObject> notices_;   // and what happened to the group, by event id
    QHash<QString, QJsonObject> callNotes_; // and the calls with this friend (a DM), by call id
    void refreshCallNotes();
    qint64 olderNext_ = -1;                 // the offset of the next page back; -1 when there is none
    bool loadedOlder_ = false, loadingOlder_ = false;
    void renderMessages();
    struct FileSend;
    void uploadFile(std::shared_ptr<FileSend> job, int index);
    void uploadChunk(std::shared_ptr<FileSend> job, int index, const QString &token, int n, int count);
    void sendWithFiles(std::shared_ptr<FileSend> job);
    void takeFile(std::shared_ptr<FileSend> job, int index);
    TakeFile takeFile_;
    QThreadPool *takePool_ = nullptr;
    bool bridging_ = false; // more arrived since the last look than one page holds: reading back until what is new joins up with what is held
    void bridgeGap(const QString &user, std::shared_ptr<QSet<QString>> held, qint64 offset, int pages);
    // A message of ours that is still being delivered, further back than the newest page, is read again (its page is) until the state is fresh.
    void refreshBack(const QString &user, double oldestTs, qint64 offset, int pages);
    static constexpr int kMessagePage = 50;
    int pageSize_ = 100;
    bool connected_ = true; // until a request fails, so the banner does not flash at start-up
    bool marking_ = false, profilesLoaded_ = false;
    int profileTicks_ = 0;
    QByteArray profilesSeen_; // the profiles as last shown, to redraw only when they change
    bool busy_[8] = { false, false, false, false, false, false, false, false };
    QSet<QString> fileRequests_;   // "<user> <message> <file>" of each request seen, to notify of new ones
    bool fileRequestsLoaded_ = false;
};
