---
title: "Ponds, from the Puddle's side"
nav_order: 18
---

*Moved here from `ezp2p/puddle/docs/ponds.md` on 2026-11-25.*

A Pond is a community server with text channels, like a Discord server. It is its own program, in the pond repository,
whose [`docs/design.md`](/wiki/pond/design/) and `api/pond.yaml` describe the Pond itself. This page covers what a Puddle does to be a member
of one, and what the owner's app sees of it.

## Who talks to the Pond

The **Puddle** does, never the app. The Puddle holds the owner's key, so it is the one that signs requests to the Pond,
exactly as it signs requests to other Puddles. The desktop app and a phone client use the Puddle's owner API
(`/api/v1/ponds/...`) as they do for everything else. A Puddle behind NAT or a Levee works the same, because the
Puddle always opens the connection.

A Pond is not a stream. It does not take part in the stream flow (asking, `access/result` callbacks, the outbox). The
Puddle keeps a record of each Pond it has joined, and calls the Pond directly.

## A Pond that couldn't prove itself

([ezp2p/pond#59](https://github.com/ezp2p/pond/issues/59); for people: [When a Pond can't prove itself](/wiki/pond/warning/).) While a
Pond is `not_proven`, the Puddle sends it only `GET /pond/v1/info`, which carries nothing of the owner's. A good receipt ends the
doubt. Being out of reach doesn't. What the owner sends meanwhile is asked about first, then refused as `502 not_proven`. A
restart forgets the doubt until the first answer.

`POST /api/v1/ponds/{pond}/trust {code}` trusts other keys. The code is `<the Pond's id>-<its sealing key, base32>` (`pondctl key
code`). The Puddle seals `/info` to that key. Only its holder can open that and answer, and the answer gives the signing key. The
id must be the same, and the keys must be that Pond's (its first key, or a valid chain). They replace the ones held.

A Pond that has restarted **locked** ([ezp2p/pond#60](https://github.com/ezp2p/pond/issues/60)) couldn't prove itself either, so the
Puddle then asks `GET /unlock/v1`, unsigned. If that is [proven](/wiki/protocol/unlock/#a-pond), the status is `locked`, and the rest
is as for `not_proven`. `POST /api/v1/ponds/{pond}/unlock/setup` makes a key, gives it to the Pond and keeps it in `pond.json`
(`can_unlock`). `POST /api/v1/ponds/{pond}/unlock` uses it.

## Joining

The owner pastes a `pond://host[:port]?invite=<token>` link and chooses a profile for the place `pond:<pond id>`.
`POST /api/v1/ponds/join` takes `{link, profile}`. The Puddle sends `POST /pond/v1/join` to that address, signed for
`*` because it does not know the Pond's id yet. The body carries the invite, the Puddle's key chain, and the profile.

On success the Pond answers with its id, name, channels and the member as it sees them. The Puddle records:

- the Pond, its key (`pond.key`, from protocol 3: refused unless its SHA-256 is the Pond's id, or it is the key the
  Pond's chain ends in), and that chain (`keys` in `pond.json`; [Replacing the key](/wiki/protocol/ponds/#replacing-the-key)).
  The chain is only ever added to. The answer must also give the sealing key that the invite named;
- the profile choice for `pond:<id>`.

Then it starts following the Pond. An invite the Pond did not accept is `409 invite_refused`; the Pond does not say why.

**An entry form** (a Pond of protocol 13; the Pond's design, "Entry form"). A Pond may ask those joining to answer its
questions first. Its `409 application_required` comes back to the app as `409 {error: "application_required", pond:
{form: {intro, questions}}}`, and the join dialog shows the form. `POST /api/v1/ponds/join {link, profile, answers}` sends
the answers (`POST /pond/v1/apply`, as a stranger, as a join is), then joins: while the application waits that is `409
application_pending`, after a refusal `409 application_declined` with the reason (and the form, to answer again), and a
bad answer `400 bad_answers` with the Pond's message. Once accepted, joining with the same invite works. The dialog's Check
again asks; nothing is kept on the Puddle meanwhile, so the owner joins again later to see.

A `puddle://` address and a `pond://` link are never mixed up. Each parser refuses the other kind with a message
saying which it is.

## Following

Each joined Pond has a thread (`federation/ponds.cpp`) that loops:

1. On start, and after a reset, it fetches `/pond/v1/info` and `/pond/v1/members`, then the newest 50 messages of
   each channel it holds nothing of yet.
2. It holds `GET /pond/v1/events?after=<cursor>` open. The Pond answers the moment anything happens, or empty after
   25 seconds.
3. It applies the events (messages sent, edited and deleted, their reactions, channels made, changed and deleted, members joining, leaving or
   changing their profile, the Pond renamed) and moves the cursor. A new channel's newest messages are fetched next.

If the Pond can't be reached, the status is `unreachable` and the thread backs off from 2 seconds to 60. A `404` that
is not about a channel means the Pond no longer knows us (we were removed). The status becomes `removed`, following
stops, and what was kept stays readable until the owner leaves.

**A Pond that moves** ([ezp2p/pond#56](https://github.com/ezp2p/pond/issues/56)). A Pond may say where it is reached, the address to
use first at the front. While connected, the Puddle tries those it puts before the one in use: at once when the list changes,
then every ten minutes. When the Pond can't be reached, or what answers can't prove it is the Pond, it tries all the others.
It moves only where `/info` is answered with the Pond's receipt, so a wrong address, or someone else's, changes nothing.

Who answers is proven as described in "Proving who answers" below; when it can't be, nothing is sent. Stopping the Puddle cuts
any request that is waiting (`puddle_net_opts.on_socket` and `puddle_sock_cut`), so shutting down never waits on a
Pond.

What the owner changes is carried by the same thread, which is woken to say it:

- a different profile for the Pond (`POST /pond/v1/profile`), with its pictures sent first where the Pond takes them (see
  "Pictures");
- new keys after a roll (`POST /pond/v1/keys`).

## Proving who answers

A Pond speaks protocol 5 (the Puddle Protocol's spec/05 and spec/09): its invite carries its sealing key (`k`), and its
`pond` object its signing `key` and `seal_key`, both kept in `pond.json`. Every call is sealed to `seal_key` and passes
`key` to the client, which believes an answer only with a good receipt (`federation/ponds.cpp`, `member_call`). No
certificate is looked at, so a Pond behind a reverse proxy, or renewing its certificate, is reached the same; what
answers without the Pond's receipt (someone else at its address) leaves the status `not_proven`, and the follower tries
again later.

The one answer a Pond leaves unsigned to a member's Puddle is the `404` for someone it doesn't know. It comes sealed
under our request's key, which only the Pond could do, so it means it no longer has us (`removed`); a plain `404`, or one
that won't open, means nothing of the kind.

A Pond joined before sealing (no `seal_key` in `pond.json`) is left out with a warning: join it again with a new invite.

## Versions

A Pond and a Puddle are upgraded apart; what ties them is the protocol, `/pond/v1` (the Pond's design, "Versions").
Within v1 things are only added, so the Puddle ignores fields and event kinds it does not know. Every `/info`, and
joining, says the Pond's `protocol` (which additions it has) and `features` (which optional parts). The Puddle keeps
both in `pond.json` and shows them on the owner's Pond, and checks them before using anything added after protocol 1,
rather than guessing from a `404`. Files are the first such part: a Pond that does not say what files it takes is sent
none.

## Files

Messages in a Pond carry files as messages between Puddles do: up to 10 each, of any kind, with an optional caption.
The Pond keeps each file once and serves it to its members (the Pond's design, "Files"). A Pond file has the same id,
chunks and hashes as a file between Puddles ([`docs/files.md`](/wiki/puddle/design/files/), "The shape of a file"), so the Puddle keeps both in the
same file store (`storage/files`), and the app shows both with the same pieces.

**What the Pond takes** is its admin's choice. `/info` and the `pond` event say it, `pond.files.max_size` (0 if the
admin turned files off), and the Puddle keeps it in `pond.json` and shows it on the owner's Pond as `files.max_size`.

**Sending.** The owner's send takes `files` as a conversation's send does: each is uploaded to (or taken by) the
Puddle first, so it is here whole. The Puddle then, before posting the message:

1. checks each against what the Pond takes (`files_off`, `too_large`);
2. begins it on the Pond with its size and chunk hashes (`POST /pond/v1/files/{id}`), and sends each chunk the Pond
   says it is missing. A file the Pond has already, from anyone, costs nothing to send again;
3. posts the message with the files, under a nonce as always.

The owner's call answers once the message is posted. A send that fails part way leaves what was sent on the Pond (the
Pond throws away files no message carries after a day), and trying again picks up where it stopped.

**Keeping a cache.** So that moving between channels and scrolling never waits on a download, each Pond has a
*fetcher* beside its follower: a second thread, so a large file never holds up the events. Whenever events bring
messages (and after a sync, and every minute) it:

1. lists the files of every message kept (the newest 200 of each channel), newest message first;
2. records each in the file store as carried by its message, under the chat `pond:<pond id>/<channel>`, so the store
   keeps the file for as long as the message is kept here. Files whose messages are no longer kept (pushed out by
   newer ones, or their channel gone) are let go: the store throws a file away when nothing carries it any more;
3. fetches whatever is not here yet, up to the owner's `files.auto_download` each (100 MiB by default), from the Pond:
   the chunk hashes, then each chunk, checked as it arrives. A download that stops picks up where it was.

What it holds is listed in `files.txt` in the Pond's folder (`<data_dir>/ponds/<tag>/`) (a line per file and message), so it knows what to
let go after a restart. Leaving a Pond lets go of all of it.

**Thumbnails.** With a Pond that has `thumbnails`, a large picture is sent with a smaller copy (the Pond's design,
"Thumbnails"). The fetcher takes the copy by itself, whatever its size (at most 256 KiB), unless `files.auto_download`
is `never`; the picture itself waits to be asked for. A `File` says `thumb` once the copy is here. The app shows it in the
picture's place, and tapping it asks for the pictures of that message and opens the viewer, which shows each copy until
the whole picture has arrived. Pictures between friends, in groups and on Pond pages have no thumbnails.

**Asking for one.** A file over `files.auto_download`, or one in a message older than what is kept (scrolled back to),
waits until the owner asks: `POST /api/v1/ponds/{pond}/channels/{channel}/messages/{message}/files/{file}/download`.
The fetcher fetches those first, and keeps them for a week past their message. For a message not kept, it asks the
Pond for that message to learn the file's size.

**Showing.** Every message the owner reads (from what is kept, or a page asked of the Pond) has its files written as
`File` objects, with their `state` (`available`, `downloading`, `waiting`, `too_large`) and `received`, from what is in
the store. When a file arrives the Pond's `version` changes, so the app looks again. The app fetches the bytes from
`/api/v1/files/{file}/content` into its own cache, as for any file.

**Bandwidth.** The owner's limits apply as between Puddles: nothing over `files.max_size` is fetched, and nothing over
`files.auto_download` without being asked. A busy Pond can still mean many small files a day; this is the cost of
not waiting on downloads, and why only the kept messages' files are fetched by themselves.

## Editing and deleting

A Pond of protocol 14 (feature `message_edits`; the Pond's design, "Editing and deleting messages") lets a member edit and
delete their own messages, and whoever may `manage_messages` in a channel (operators and administrators everywhere) delete
anyone's there. What was edited or deleted is not lost on the Pond: it keeps a **message log**, every text a message had and
its files, for whoever may `view_message_log`, until someone who may do both erases a deleted message for good.

- **Hearing of it.** `message_edited` carries the message as it reads now, with `edited` (ms): the Puddle puts it in place of
  what it keeps of that message. `message_deleted` (`{id, channel}`) makes it forget the message; the fetcher then lets go of
  its files, as for any message no longer kept. An edit or deletion of a message the Puddle doesn't keep changes nothing, and
  an "edit" that names another author is ignored. The Pond rewrites its earlier events too, so catching up never brings back
  what was taken back.
- **Ours.** `POST /api/v1/ponds/{pond}/channels/{channel}/messages/{message}/edit {body?, files?}` (`files`: the ids it keeps;
  an edit only drops files) and `/delete`, relayed to the Pond. Once the Pond says yes the Puddle keeps the change at once,
  rather than waiting for the event. A Pond without the feature is `409 no_edits`.
- **The log.** `GET .../channels/{channel}/log?before=&limit=` (newest first) and `.../messages/{message}/versions` (one
  message), relayed and cleaned as everything from a Pond is: each message with `deleted` (`{ts, by}`), `versions`
  (`[{text, ts, until, files}]`), `removed` (the ids of files an edit dropped), and its files written as a message's, with what
  is here of each. A file of the log is fetched with the message's `/files/{file}/download`: the fetcher, not finding the
  message kept or in the channel's history, asks the Pond for its versions to learn the size. `.../messages/{message}/purge`
  erases a deleted one.

In the window (`chat/PondPage.qml`), as in a conversation: hovering a message shows a pencil (ours) and a bin (ours, or anyone's
for whoever may manage messages there), and its right-click menu Edit and Delete…. Editing is in place: Enter saves, Esc
cancels, Up in an empty box edits our last message, and each file has a cross to take it off (an edit with no words and no
files left asks to delete instead). Deleting asks first. An edited message shows "(edited)", with when on hovering. Whoever may
read the log there has a clock in the channel's header that opens it (`chat/MessageLog.qml`), and Edit history in an edited
message's menu: each message with who deleted it and when, every earlier text, its files to save, and Erase for good… (asking
first) for whoever may also manage messages. Roles and a channel's Permissions show the two new permissions where the Pond
has them.

## Replies, reactions and mentions

A Pond of protocol 15 (features `replies`, `reactions` and `mentions`; the Pond's design, "Replies, reactions and mentions")
lets a message answer another, members react with an emoji, and a message name members, roles or everyone.

- **Replies.** A send may say `reply_to`: a message in the same channel. The reply carries `reply`, the Pond's quote of what it
  answers as that reads now (`{id, author, text, files?}`, or `{id, deleted: true}`). The Puddle keeps it with the message and
  keeps it in step itself: after a `message_edited`, the replies kept here to that message quote it as it now reads, and after a
  `message_deleted` their quotes say it is gone (the Pond rewrites its own earlier events the same way).
- **Reactions.** `POST .../messages/{message}/react {emoji}` and `/unreact`, relayed; the answer, and the event
  `message_reactions`, say the message's reactions as they are now (`[{emoji, count, members}]`), which the Puddle keeps in
  place of what it had. A Pond without the feature is `409 no_reactions`.
- **Mentions.** Written in the text as `<@member id>`, `<@&role id>` and `@everyone`; the Pond says whom a message mentions in
  `mentions`, and the Puddle keeps that with it. A new message (a `message` event, newer than what is kept) from someone else
  that names us, a role we hold, or everyone is **counted** for its channel: `mentions` in each channel of the Pond's summary,
  kept in `pond.json` across restarts, until the owner has seen it (`POST .../channels/{channel}/seen`). An edit that adds a
  mention tells nobody, as on Discord.

In the window (`chat/PondPage.qml`): hovering a message shows a smile (react) and a curved arrow (reply) beside the pencil and
bin, and its menu Reply and Add reaction. Replying puts a "Replying to" bar over the box (Esc cancels); a reply shows the line it
quotes above it, and clicking that brings the message into view if it is loaded. Reactions are chips under a message, ours
marked; clicking one adds or takes back ours, and hovering says who. The picker (`chat/EmojiPicker.qml`) is a small set, the
last ones used first. Mentions show as `@name`; a message that mentions us is tinted, with a bar down its side. Typing `@` in the
box offers members whose name starts so (and, for whoever may `mention_everyone`, `@everyone` and roles); Up and Down choose,
Tab or Enter takes one, and `@Name` in the box is sent as `<@id>`. A channel with mentions not seen has a red count in the
channel list and the Pond on the rail; the window's title and the Dock count them. A new one in a channel not in front of the
owner is a notification, which clicked opens that channel. A channel open in a window in front is seen at once.

## Pictures

A Pond with the feature `pictures` (protocol 6; the Pond's design, "Pictures") keeps small pictures by their SHA-256: its
icon, and the pictures in its members' profiles. That hash is the one a profile already names a picture by, so a Pond
member's picture is kept and shown exactly as a friend's is ([`docs/profiles.md`](/wiki/puddle/design/profiles/)): in `<data_dir>/media/<hash>`, served to
the app by `GET /api/v1/media?hash=`.

- **Ours.** Whenever the follower shows the Pond our profile (after joining, when the owner chooses another profile, or edits
  the one it shows), it first sends each of its pictures (`POST /pond/v1/pictures`, the bytes) and names only those the Pond
  took. A picture over 1 MiB, what a Pond keeps, is left out with a line in the log; so is every picture for a Pond without
  `pictures`. Joining sends the profile without pictures (we are not a member until it is answered), and the follower then
  sends it again with them. A picture whose sending failed (the Pond away for a moment, or answering with an error) would
  otherwise stay missing until the profile next changed, so after each sync the follower looks at our member there: if it
  doesn't name every picture of our profile that a Pond can keep, the profile goes again, with them. Only a `2xx` answer to
  `POST /pond/v1/profile` counts as said.
- **Theirs, and the icon.** The fetcher (see "Files") first fetches every picture the Pond shows us that is not here: the
  icon (`pond.icon` in `/info` and the `pond` event) and the avatar, banner and background of each member's profile, from
  `GET /pond/v1/pictures/{hash}`. Each is checked against what named it (hash, size, the kind of image from its own first
  bytes) before it is kept. Then the Pond's `version` moves on, so the app looks again.
- **Setting the icon.** An operator or administrator chooses a picture in Server Settings, Overview. The app uploads it to
  our Puddle (`POST /api/v1/media/upload`), then `POST /api/v1/ponds/{pond}/admin/icon {hash}`: the Puddle sends the
  picture to the Pond and names it (`/pond/v1/admin/icon`). `{hash: null}` takes it away. The owner's Ponds carry it as
  `icon` (`{hash, mime, size}` or null).

In the window, the rail shows a Pond's icon in place of its initials once the picture is here, and members' pictures show in
the member list, beside their messages and in voice channels.

## Roles

A Pond has operators and administrators who run it from the app (the Pond's design, "Roles"). The Puddle's part:

- **Being offered one.** The Pond's admin offers a role with `pondctl member offer`. It arrives as a `role_offer` event
  sent to us alone (and in `/info` as `offer`, for after a reset). The Puddle keeps it in `pond.json` and shows it on
  the owner's Pond as `offer`; the app shows a card under the Pond's name with **Accept** and **Decline**. The answer
  goes to the Pond (`POST /pond/v1/roles/answer`), and the role takes effect at once. The app's "Copy my id", in the
  Pond's menu, is what the owner gives the admin to name them.
- **Knowing roles.** Every member, and `me`, carries `role` (`operator`, `administrator` or `member`), kept with the
  members and shown on the owner's Pond as `role`. The app marks operators and administrators in the member list.
- **Using one.** The owner's admin routes (below) are relayed to the Pond's `/pond/v1/admin/...` as they are, signed by
  the Puddle, and the Pond's answer is passed back. Nothing is checked or kept here beyond that: the Pond decides who may
  do what, and its events bring the results (a new channel, a member gone) as for any change. A Pond that does not know
  the route for us (we hold no role) answers `404`, which the owner is told as `409 no_role`.

- **Muting** (protocol 7). An operator or administrator mutes a member for a while or until unmuted
  (`/admin/members/{member}/mute {until?}`, `/unmute`). Every member carries `muted` (`{until}` or null), kept with the
  members. A muted owner's send is refused as `409 muted`, which the window says, and its message box says until when.

- **Roles for channels** (protocol 9, feature `channel_roles`; the Pond's design, "Roles for channels"). Separate from the
  rank above: operators and administrators make named roles, give them to members, and leave a channel to some roles;
  they also set the channels' order, which members can't change. The Pond only tells a member about channels they may
  see. The Puddle keeps the Pond's `roles` in `pond.json`, each member's `roles` with the members, and each channel's
  `roles` (absent for everyone) with it. A `channels` event replaces the whole list of channels, keeping what is held of
  each still there and forgetting the rest; `role` and `role_deleted` keep the roles. The owner's routes are
  `/admin/roles/create`, `/admin/roles/{role}/edit`, `/delete`, `/admin/members/{member}/roles`,
  `/admin/channels/{channel}/roles` and `/admin/channels/order`, relayed like the rest.

- **Permissions** (protocol 10, feature `role_permissions`; the Pond's design, "Permissions"). A role also says what its
  members may do (`permissions`: `manage_pond`, `manage_channels`, `manage_roles`, `manage_invites`, `kick_members`,
  `ban_members`, `mute_members`), has a `color` (or null) and `hoist` (shown apart in the member list), and the roles are in
  an order, highest first, as `/info` gives them and as the Puddle keeps them; `role_order` reorders them. An operator or
  administrator may do all of it. A member whose roles let them may use those admin routes, but only below their own
  highest role: they act on members whose highest role is lower, and change, give and move only roles lower than theirs.
  The window works out what the owner may do from their roles (`Ponds.canKick` and the rest), shows Server Settings with
  only those sections, and shows on someone's card and menu only the actions it may take on them. The owner's route for
  the order is `/admin/roles/order`.

- **Pages and the banner** (protocol 11, feature `pages`; the Pond's design, "Pages"). A Pond shows pages above its
  channels: markdown for now (`kind`), with files. The Puddle keeps the list of pages (`pages`: id, title, kind, updated)
  with the Pond, in its order, and follows `page`, `page_deleted` and `page_order`; it keeps the `banner` as it keeps the
  icon, and fetches its picture the same way. A page's body is asked of the Pond when it is opened
  (`GET /api/v1/ponds/{pond}/pages/{page}`), and its files are given as a message's are, with what is here of each; those
  up to `files.auto_download` are fetched then by themselves, and a larger one with
  `/pages/{page}/files/{file}/download`. They are kept a week, as files asked for are. The owner's routes are
  `/admin/pages/create`, `/admin/pages/{page}/edit`, `/delete`, `/admin/pages/order` and `/admin/banner`; a page's files
  that are here whole are sent to the Pond before the page names them.

In the app, the Pond's name drops down its menu, as Discord's server menu does: **Server Settings** (for an operator
or administrator), **Appear as…**, **Copy my id**, and **Leave Pond**. Server Settings opens over the window, with
sections on the left (Overview, Channels, Roles, Members, Invites, Bans, Applications, Shop; each only for whoever may use
it, and where the Pond has it) and each section's settings on the right (`shell/PondSettings.qml`). Invites makes one with an expiry (30 minutes to 7 days, or never) and a number of uses (or no
limit), copies its link at once and shows it to copy again, and lists those that can still be used (made there or with
`pondctl`), each with Copy link and Revoke.

**Roles** is laid out as Discord's (`shell/PondRolesPane.qml`): the roles on the left, highest first, each with how many hold
it and arrows to move it, a field to name a new one, and @everyone under them (protocol 13); the one chosen on the right in
tabs: Display (name, colour, shown apart), Permissions (in groups: General, Membership, Text, Voice, Events and shop; each a
switch, and only those the owner has themselves can be turned on) and Members (who holds it). @everyone has Permissions
alone: what every member may do (`POST /api/v1/ponds/{pond}/admin/everyone`).

**Channels** lists the channels, each with arrows, and a cog that opens it on a page of its own
(`shell/PondChannelEditor.qml`): Overview (name, topic, Delete) and Permissions, as Discord's: @everyone and each role the
channel says something of on the left (Add a role… to add one), and for the one chosen each permission the channel may
set, with three choices: denied here, as the roles say (/), or allowed here. Private is the quick way to leave it to some
roles: everyone is denied View channel, and roles added then are allowed it. Save sends them all at once
(`/admin/channels/{channel}/overrides`). The app works out from these what the owner may do in a channel (`Ponds.mayIn`):
a channel they may not write in says so in its composer, and its paperclip is off where they may not attach.

**Applications** lists those waiting to be let in, with their answers, Accept and Decline (with a reason they see), and
those answered under them; the section's name says how many wait. **Shop** connects Stripe (a key the Pond keeps and never
shows again, Disconnect, and whether it is in test mode) and lists every order. The member list
puts members under their highest role that is shown apart, with a heading for each, then everyone else under Members.
Someone's card shows the roles they hold, each with its colour, and a + to give or take roles for whoever may. Overview
sets the Pond's banner, beside its icon; a Pond too old for a banner and pages says so there. A banner may be an animated
GIF (up to 1 MiB, sent as it is), which plays in a loop.

**Name colours** (a Pond of protocol 12, feature `role_colors`; the Pond's design, "Role colours"). A name shows in its
owner's profile colour. A member who holds a coloured role can choose, from the Pond's menu ("Name in my role's colour"),
to have it show in the colour of their highest coloured role instead (`POST /api/v1/ponds/{pond}/role_color {use}`). Roles in
Server Settings has a switch for whoever may manage the Pond, "Everyone's name in their role's colour"
(`/admin/role_colors {enforced}`); while it is on, the menu item is gone. Pictures' letters keep the profile colour either way.

A Pond's pages are listed above its channels in the channel list, under a line of their own, each with its kind's icon (and a
lock when only some roles see it), with a + for whoever may manage pages (it asks for a title and, where the Pond has them,
a kind, and the new page opens). A page shows where a channel's messages would be (`chat/PageView.qml`): its markdown, where
#channel-name is a link that opens that channel and each `![](media:name)` shows that picture of its media, as wide as the
page; then what its kind adds; then its files that aren't pictures, as a message's. Its header has Edit, Move up, Move down
and Delete for whoever may manage pages. Editing it is its title (with Cancel and Save beside it) and four tabs: Page (the
markdown), Media (its pictures and files, each with Insert, which puts it in the markdown at the cursor, and a cross; Add
pictures or files), the kind (which it is, and its settings: the roles it offers, the form's questions, the shop's currency)
and Who sees it (everyone, or some roles). The kinds (`chat/PageRoles.qml`, `PageEvents.qml`, `PageForm.qml`, `PageShop.qml`):

- **Roles to pick**: each role offered, with what it is for, and Take or Leave (`POST .../pages/{page}/roles`).
- **Events**: those coming, soonest first, and the last month's; each with when, where (a #channel is a link), Going and
  how many go. Whoever may manage events adds, changes and deletes them there.
- **Entry form**: what those joining are asked; whoever may manage applications sees how many wait, and opens them.
- **Shop**: the items, each with its picture, price, how many are left, and Buy (or Give, for one paid as wished). Buy asks
  the Pond for a Stripe link for that order alone and opens it in the browser; the order shows under the items, waiting,
  until the Pond sees it paid. Whoever may manage the shop adds, changes, takes off sale and deletes items there.

The banner shows over the Pond's name. Members gives
and takes roles from a menu beside each member, and shows the roles each holds. A channel only some roles see has a lock
beside its name in the channel list.

**Voice moderation** (protocol 13): someone's menu, while they are in a voice channel, has Mute in voice and Disconnect from
voice for whoever may there (`POST /api/v1/ponds/{pond}/voice/members/{member}/mute {muted}`, `/disconnect`). Someone
muted by a moderator, or not let speak in the channel, has a red crossed microphone under it; a Puddle disconnected by a
moderator ends its session ("A moderator disconnected you") and doesn't join again by itself.

The Pond never calls the Puddle for any of this. A Puddle always opens the connection: the offer comes on the event
stream it already follows.

## What is kept

`core/ponds.cpp`, in `<data_dir>/ponds/<pond id>/`:

- `pond.json`: the Pond as it last told us (with its protocol and features), our cursor, the address in use, and the newest list of addresses it told us.
- `members.jsonl`: one member per line, with the profile they chose for the Pond.
- `<channel id>.jsonl`: the newest messages of a channel, at most 200, with what each says of its files, and when it was last
  edited; what it replies to, its reactions and its mentions (protocol 15). A deleted one is taken out.
- `files.txt`: the files the fetcher holds in the file store for this Pond's messages (see "Files"). The files
  themselves are in `<data_dir>/files/`, with every other file.

Everything is cleaned before it is kept: text as text from strangers, channel names to their rules, and profiles with
`puddle_profile_wire_clean`. A Pond that sends something malformed changes nothing. Older history is not kept; it is
asked of the Pond when the owner scrolls back to it. A page that joins onto what is kept is added to it, up to 200.

Leaving deletes the folder.

## The owner API

| Route | What it does |
|---|---|
| `GET /api/v1/ponds` | `{version, items}`: each Pond with its status and channels. `version` changes whenever anything kept does, so an app polls it cheaply. |
| `POST /api/v1/ponds/join` | `{link, profile}` → the Pond (`201`) |
| `GET /api/v1/ponds/{pond}` | The Pond, with `me` and its `members` |
| `GET /api/v1/ponds/{pond}/channels/{channel}/messages?before=&limit=` | Oldest first, `{items, more}`. From what is kept when it can answer, else from the Pond. |
| `POST /api/v1/ponds/{pond}/channels/{channel}/messages/send` | `{body, files, reply_to?}`. Each file is sent to the Pond first; the message is sent with a nonce, so a retry never posts twice. |
| `POST /api/v1/ponds/{pond}/channels/{channel}/messages/{message}/files/{file}/download` | Fetch a file that did not come by itself, or one the message log shows (`204`) |
| `POST /api/v1/ponds/{pond}/channels/{channel}/messages/{message}/edit` | `{body?, files?}`: ours; answers the message as it now reads (protocol 14) |
| `POST /api/v1/ponds/{pond}/channels/{channel}/messages/{message}/delete`, `/purge` | Delete (ours, or with `manage_messages`); erase a deleted one for good |
| `POST /api/v1/ponds/{pond}/channels/{channel}/messages/{message}/react`, `/unreact` | `{emoji}`: our reaction, added or taken back (protocol 15) |
| `POST /api/v1/ponds/{pond}/channels/{channel}/seen` | The owner has seen the channel: its mentions of us are no longer counted (protocol 15) |
| `GET /api/v1/ponds/{pond}/channels/{channel}/log`, `.../messages/{message}/versions` | The message log, `?before=&limit=`; one message's (with `view_message_log`) |
| `POST /api/v1/ponds/{pond}/profile` | `{profile}`: id or null |
| `POST /api/v1/ponds/{pond}/leave` | Tells the Pond if it can be reached, and forgets it either way |
| `POST /api/v1/ponds/{pond}/offer/accept`, `/offer/decline` | Answer the role the Pond offers (`404 no_offer` if none): `{role}` |
| `POST /api/v1/ponds/{pond}/admin/pond` | `{name?, description?}` |
| `POST /api/v1/ponds/{pond}/admin/icon` | `{hash}`: a picture this Puddle holds, sent to the Pond and made its icon; `null` for none |
| `POST /api/v1/ponds/{pond}/admin/channels/create` | `{name, topic?}` |
| `POST /api/v1/ponds/{pond}/admin/channels/{channel}/edit`, `/delete` | `{name?, topic?}` for edit |
| `POST /api/v1/ponds/{pond}/admin/channels/{channel}/roles` | `{roles}`: null for everyone, or role ids (protocol 9) |
| `POST /api/v1/ponds/{pond}/admin/channels/order` | `{channels}`: every channel's id, first to last |
| `POST /api/v1/ponds/{pond}/admin/roles/create` | `{name}`: the role made, `{id, name}` |
| `POST /api/v1/ponds/{pond}/admin/roles/{role}/edit`, `/delete` | `{name}` for edit |
| `POST /api/v1/ponds/{pond}/admin/members/{member}/roles` | `{roles}`: the role ids they hold now |
| `POST /api/v1/ponds/{pond}/admin/members/{member}/remove`, `/ban` | `{reason?}` for a ban |
| `POST /api/v1/ponds/{pond}/admin/members/{member}/mute`, `/unmute` | `{until?}` (ms) to mute; none: until unmuted |
| `GET /api/v1/ponds/{pond}/admin/bans` | Who is banned, as the Pond says |
| `POST /api/v1/ponds/{pond}/admin/bans/{member}/unban` | |
| `GET /api/v1/ponds/{pond}/admin/invites` | The invites that can still be used, each with its `pond://` link |
| `POST /api/v1/ponds/{pond}/admin/invites/create` | `{uses?, expires?}` (ms): the invite made, with its link |
| `POST /api/v1/ponds/{pond}/admin/invites/{token}/revoke` | It stops working at once |

Errors: `no_pond`, `no_channel` and `no_profile` are `404`. `bad_text` is `400`. `slow_down` is `429`.
`invite_refused`, `removed`, `muted`, `no_file`, `files_off`, `too_large`, `no_pictures`, `no_role`, `no_edits`, `no_replies` and `no_reactions` are `409`. `bad_reply` and `bad_emoji` are `400`. `no_picture` is `404`. The admin routes pass on
what the Pond says: `204` when done, `400` with a `message` to show, `404 no_channel` or `unknown_role`, `409 outranked`, `not_yourself` or `channels_changed`. `unreachable`, `not_a_pond`, `certificate_changed`, `not_proven` and `failed` are `502`.

## Voice channels

A Pond's voice channel (its [`docs/voice.md`](/wiki/pond/design/voice/)) is a place to drop into and talk, as on Discord. It is not a call: nothing rings,
nothing alerts anyone, nothing is noted in a chat, and it isn't in `/api/v1/calls`. The Pond forwards: each member's Puddle
makes one WebRTC connection to it, sends its owner's voice up an Opus track, and gets every other voice back over a data
channel (`frames`), each frame marked with its sender's slot in the channel (2 bytes), its RTP timestamp (4) and the Opus
frame.

- **Who carries it.** The Puddle, beside its calls (`federation/pondvoice.cpp`): the same UDP port (`calls.port`), the same
  device at the end of it (the window, for now; a phone's leg later), and one at a time with calls. In a voice channel, a
  friend's ring is answered `busy`, and their window says "*Ann* is already in a call"; starting or answering a call is
  `busy` too, and so is joining a voice channel while in a call. The owner leaves one to start the other. Joining another
  voice channel leaves this one, keeping muted and deafened.
- **The path.** The Puddle offers, signed like every request to a Pond (`POST /pond/v1/channels/{c}/voice/join` with
  `{sdp, udp}`), and the Pond answers with its own description, its voice UDP port and our slot. The Puddle adds the Pond's
  address at that port as a candidate: the Pond is the one with a public address, so this works from behind NAT, with no
  STUN or TURN. The Pond adds the address the request came from.
- **Whose voice.** Who has which slot comes from the Pond's `voice` and `voice_left` events, and `voice` in `/info`, kept in
  memory by `core/ponds` (`puddle_ponds_voice_member`). A frame from a slot not heard of yet goes to the device as
  `slot:<n>` until the event comes.
- **Muted, deafened.** `POST /pond/v1/voice/{session}/state` tells the Pond, which tells everyone. Muted, the Puddle sends
  nothing and the Pond forwards nothing; deafened, the Pond sends nothing and the Puddle drops anything that comes.
- **Going away.** A connection that doesn't come up within 20 seconds, or drops and isn't back within 10, has ended
  (`failed`); one the Pond no longer has (`404 no_session`) has ended (`removed`). An ended one stays, with why, until the
  owner leaves it or joins again, so the window can say so. Leaving tells the Pond; so does stopping the Puddle.

The owner's routes: `POST /api/v1/ponds/{pond}/channels/{channel}/voice/join`, `GET /api/v1/voice`,
`POST /api/v1/voice/state {muted?, deafened?}` and `POST /api/v1/voice/leave`. A Pond's channels say their `kind`, and a
voice channel who is in it (`voice`).

In the window (`PondSidebar.qml`), a voice channel has a speaker instead of `#`, and who is in it underneath, ringed while
they talk. Clicking it shows its messages, as for any channel (a voice channel takes text too); the phone beside it joins
its voice, with nothing to answer, and while in it becomes a red one to leave. While in one, a panel slides up at the foot of the
left-hand list, above your own row (`VoicePanel.qml`, as Discord has it, and the same for a call: [`docs/calls.md`](/wiki/puddle/design/calls/)). It has the channel and Pond (a click on the name goes to the channel), whether it is connected, and
mute, deafen, camera, screen, pop out and leave. Your row under it keeps Settings in reach. Who is talking comes from the frames arriving (the Mixer
in `callaudio.*`: anyone heard from in the last 300 ms), and this end from its own microphone. How the microphone goes is
the owner's choice in Settings (`TalkGate`): voice activation (the default: sent while louder than a threshold, held 300 ms
after so word endings aren't cut off; the Settings show how loud you are against it), or push to talk (only while a key of
the owner's choosing is held, while the window is in front). Between, nothing is sent at all, which is how the others see
who is talking. A call sends the microphone always, unless muted.

**Cameras and screens.** The connection to the Pond also carries the owner's camera (`video`) and shared screen (`screen`),
sent while on (`/voice/state {camera, screen}`, which the Pond tells everyone), and 16 tracks that only come in, `v1` to
`v16`. The Puddle watches everyone else's camera and screen by itself (`POST /pond/v1/voice/{session}/watch`): each new one
takes the first free track and keeps it until it goes, so nobody's picture moves, up to 16 at once. They reach the device
as from the member's id, or `<id>/screen`. In the window the video pane (as in calls: [`docs/calls.md`](/wiki/puddle/design/calls/), "The video pane")
sits above the voice channel's messages while you are in it and someone's camera or screen is on; full size and pop out
work the same, from the buttons on the pane or the panel.

Tested in `pondvoice_test` (a real Puddle and its window models against a stand-in Pond that speaks the voice routes with
libdatachannel: also cameras and screens both ways, and watching), `callaudio_test` (the gate, and who is talking), and the
pond repository's `e2e_test` (two real Puddles in a real Pond's voice channel).

## In the app

The rail at the left of the window shows a round button for each Pond (its icon, or its initials when it has none), then a
**+** to join one. Opening a
Pond replaces the conversation list with its channels. The name at the top has a menu to choose how you appear there,
or to leave. The page is the open channel. The right-hand panel lists the members. A Pond that can't be reached or has
removed us has a mark on its icon and a banner over its channel.

**Someone's card and menu.** A click on someone's name or picture (beside their message, or in the member list) opens their
card just under the name (`components/ProfileCard.qml`): a band in their name's colour or gradient, their picture, name,
pronouns and blurb, their role, and whether they are muted and until when. A right-click opens the menu about them
(`components/PersonMenu.qml`): Profile, Message (a friend: a Pond member's id is their user id), and for an operator or
administrator who outranks them, Mute… (60 seconds to a week, or until unmuted) or Unmute, Kick, and Ban… (with a
reason). Only what the viewer's role allows is shown; the Pond decides in the end. A muted member has a crossed-out
microphone in the member list. The same card and menu (Profile and Message) work in conversations and on a group's
members, showing someone's profile for the group, or as they show it to us directly (`Chats.card`, `Chats.loadCard`).

Files look and work as in a conversation: photos and videos in a grid, other files as cards, opened in the window or
saved. The message box has the paperclip, and takes dropped and pasted files. `FileActions.qml` (saving, opening,
viewing) and `AttachmentTray.qml` (the files waiting to go) are shared by both pages; `Composer.target` sends to the
open channel instead of the open chat.

## Markdown and typing

A message's markdown is shown in conversations and Pond channels (`gui/app/markdown.h`): the text on the wire is as typed,
raw HTML stays text, pictures are never loaded, only web and mail addresses become links, and a spoiler (`||...||`) never
shows in a preview. With a Pond that has `typing`, the channel says who is writing.

## Not yet

- Unread counts and notifications for Pond messages.
- A cap on the room a Pond's files take here. Only the 200 newest messages per channel are kept, so it is bounded,
  but by the Pond's limits, not the owner's.
- A setting for which Ponds fetch files by themselves; today every Pond does, up to `files.auto_download`.
- Asking again, refusals and the other notes between Puddles ([`docs/files.md`](/wiki/puddle/design/files/)) do not apply to a Pond: it serves
  any member.
- Jumping to a message a reply quotes that is further back than what is loaded; a mention of a message later deleted stays
  counted until the channel is seen; `@here`, and custom emoji.
- A message deleted while the window shows it from further back than the newest page stays on screen until the channel is
  opened again (it is gone from what is kept, and from the Pond).
- In a voice channel: a phone (roadmap 9.3). Push to talk works only while the window is in front. More than 16 cameras and
  screens at once are not all watched.
- An application waiting is not remembered by the Puddle: the owner joins again (or presses Check again) to see where it
  stands, and a phone doesn't see it.
- The phone's screens don't have page kinds, the shop, or the new Server Settings yet.
- A Pond changing its certificate: today the member must leave and join again. See the Pond's design, "Not yet".
- Whether a Pond sees the same key as everyone else, or one derived for it ([`discuss-later.md`](/wiki/decisions/open-questions/)).
