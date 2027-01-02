# Group chats: private and public groups

Russian version: [2026-12-18-group-chats-design.ru.md](2026-12-18-group-chats-design.ru.md). If the two differ, this one counts.

Status: written 2026-12-18 from the user's design and the review of it. Changed on 2026-12-19 by the user's decision: the group's keys come from its title, not from a random value. On 2026-12-21 the join form (`door`) was added, from the mini apps design. On 2026-12-22 the user split a group into a chat and posts; limits for each person, `hide` and a warning when a private group's key has leaked came with that. The same day limits for each admin were added, and all these numbers became settings of the group that the owner can change. It was also decided then that the members are not asked when a private group becomes public, and that PyBitmessage users are out of scope. So a public group no longer sits on an existing chan: it has one chan of its own, which every app works out from the coordinator's address, and the same messages as a private one. The guards against twin groups came with that, and after them the guards against an old state that comes back and the rule that the app sends nothing into a group before it has caught up with the network. The list of members of a public group became open. The coordinator acknowledges nothing, and the owner can run it on a server. The small points of the second review are in as well, and so is its last question: a request to get in lives 7 days and has no price in computing. **Approved by the user on 2026-12-22.** Everything marked **(my call)** is a decision the user has not made; any of them can be overruled.

## 1. Intent

A chan has no defence against spam: whoever knows its passphrase can write in it. On 2026-12-18 the chans #bitmessage and #general took 289 machine-written posts between 15:00 and 19:15 UTC, 262 of them each from an address used once and 27 posted as the chan itself. Blocking senders does nothing against that.

A **group** is a place to talk where somebody decides who may write. It belongs for good to the person who made it, its **owner**. The owner lets people in and puts them out, and may appoint **admins** who do the same. A group can have a name that a nickbot knows, `+bitmessage`. It is one of two kinds, chosen when it is made, and the owner can change the kind later:

| | Private | Public |
|---|---|---|
| Who reads | members | anyone |
| Who writes | members | members; what others write is not shown |
| A removed person | stops receiving | can still read, can no longer write |

A *member* is an address on the group's list, in both kinds. A *follower* reads a public group without being on the list. Groups of both kinds need an app that implements this design. PyBitmessage and ynotbit up to 0.9.0 can neither read nor write there.

Either kind has two parts:

- **The chat** is for quick talk. It looks like the Chats page and takes many short messages.
- **Posts** are for what should not scroll away: a subject and a text with pictures. They look like the Channels page. Each new post shows a link to itself in the chat.

Below, a member's *message* is either of the two.

## 2. Goals, non-goals, anti-goals

Goals:
- An outsider cannot write into a private group at all. With a leaked key they can send into its chan, but no member's app shows or stores it. What an outsider writes into a public group is not shown, stored or counted. The one exception is a request to write, which the owner and the admins see.
- A person removed from a private group can read nothing written after the next key change.
- Admins can let people in and hide what others write while the owner's computer is off.
- The owner can put the coordinator on a server. Then the group goes on for as long as the owner is away.
- A member who comes back within 28 days finds the group again without asking anybody.
- The owner can restore the group on another computer. That takes the owner's identity and the group's title.
- Nobody writes anonymously in a group.
- One member cannot drown the group. Each person has limits, and what goes over them is folded and not stored.
- An admin who turns bad can do only so much harm. What goes over an admin's limits for a day waits for the owner, who can also undo what the admin did.

Non-goals:
- Apps that do not implement this design, PyBitmessage among them.
- Groups on an existing chan such as #bitmessage. Every group has a chan of its own, and people in an old chan can be told of it with an ordinary post there.
- Hiding the members of a private group from each other.
- Hiding who is in a public group.
- Forward secrecy. Keys are long-lived, as everywhere in Bitmessage.
- Handing a group over to another owner.
- Files in the chat, reactions, mentions and read receipts in the first version. Posts take pictures and files, as letters do.
- A button to report a message. A member can write to the owner or an admin in an ordinary chat.

Anti-goals (what would make this a failure even if it works):
- A private chan's key that becomes public, or that reaches somebody who was removed.
- A switch from private to public that opens what was written before.
- Invites that become the next way to send spam.
- The app asking a nickbot something the user did not ask for (`docs/nickbot.md`, Privacy).
- The app deleting messages on its own. What is in the mailbox goes only by the user's action.

## 3. Facts the design rests on

- Reading a message needs only the recipient's encryption key (`Wire::decodeMessage` uses `recipient.keys + 32`). Writing needs the recipient's *public* encryption key, which ynotbit never gives out for a chan (`Delivery::scan`, `!i.chan`).
- Whoever has a chan's reading key can also write into the chan, because the public key follows from it. But every message is signed, and `Wire::decodeMessage` takes it only if the signature fits the keys that make the sender's address. So a leaked key lets an outsider read and send, but not write in a member's name.
- A letter's signature covers its expiry, its recipient and its text, so a message cannot be moved to another chan. It does not cover the proof-of-work nonce, so anyone can send the same message again as a new object with a new hash.
- A network object lives 28 days at most. **ynotbit nodes keep objects after they expire, 90 days or 2 GiB by default.** Whoever gets a key can read everything their own node has kept under that key. The node's store notes when each object came.
- A change in the vault's identities restarts the scan from the first kept object (`Mailbox::bindIdentities`).
- A broadcast is found by its tag, without trying keys (`BroadcastWatch`), and kept broadcasts can be read again cheaply (`catchUpBroadcasts`).
- A broadcast's signature can still be checked after its life has ended: `Wire::decodeBroadcast` does not look at the expiry. So an old state of a group can be given back by anybody who kept it.
- ynotbit 0.9.0 throws away a whole nickbot answer when one name in it has a prefix it does not know (`parseTrailer`).
- People who write to the user join the address book as their mail arrives. Invites must not do that.
- A node that has just been started gets its first connection after 4 to 8 seconds and the first list of objects after 9 to 10. Three outgoing connections within 55 seconds were there at one node of three (measured on 2026-12-22). It takes the node up to 2 minutes to notice a dead connection (`NTB_SOCKET_KEEPALIVE_*` in `third_party/notbit/src/ntb-socket.c`). On a Mac the first object after a sleep came 79 seconds after the wake in the median, and in every third case after more than two minutes (measured on 2026-12-23 with 0.9.0).

## 4. Approaches

| Approach | For | Against |
|---|---|---|
| A. A shared chan whose key changes when somebody is removed (the user's design) | one post is one message, however many members; a removed person stops receiving | a key change has to reach everybody and needs the owner's app |
| B. A chan with a public key and a signed list of who may write | nothing secret to hand out, nobody gets lost | a removed person can still read |
| C. A copy of every post to every member | no shared key, receipts work | the proof of work of a post is multiplied by the members |
| D. A bot that passes every post on | simplest for members | silent whenever the bot is off |

The user chose A and B on 2026-12-18, as the two kinds of one group. They share the coordinator, the list, the admins and the names, and differ only in the chan.

**What the user decided:** the owner is for good; the coordinator's address is derived from the owner's keys and the group's title, with nothing random in it, so that the group can be restored on another computer; the title is required; an invite has to be accepted; adding people keeps the chan; removing people moves the group to the next chan; admins invite and remove; anonymous posts are not shown; the prefix is `+`; a group is private or public and can be switched.

**Decided by the user on 2026-12-22:** a group has a chat and posts. The chat looks like the Chats page and allows more messages, posts look like the Channels page does now, and a new post shows a link in the chat. Each part has its own limits for one person (section 10), and the owner's app warns when a private group's key has leaked (section 10). One admin can let in and remove only so many people in a day, and the rest waits for the owner. All these numbers are settings of the group, and the owner can change them (section 10). When a private group becomes public, all its members move at once and are not asked, at least in the first version (section 9).

**Also decided that day:** PyBitmessage users are out of scope. Nobody can take part in a group without an app that implements this design. So a group never sits on an existing chan, and both kinds have one chan of their own and the same messages (sections 5 and 7). That stops twin groups too, public groups that show the messages of another group's members among their own: the chan is made from the group's address, so a twin has another chan. The state carries the owner's signature (section 6), a name keeps a "?" until a nickbot has confirmed it (section 11), and the owner, the admins and those who have not written yet are marked (section 13). If the owner's app goes on from an old state, after a restore or with an old copy of the mailbox, the apps of members who have a newer one send it (sections 6 and 8). And no app sends anything into a group before it has caught up with the network, which takes more than reading its own node's store to the end (section 12).

**The list of a public group is open,** decided by the user the same day. At first it held hashes of the addresses, so that nobody could read it. But whoever knows an address could have checked it against the hashes, and to hide people properly every message would have had to carry a secret of its writer. In a public group that is not worth it: one can read it without joining, whoever writes shows their address anyway, and the invite says beforehand who will see it (section 8).

**The coordinator acknowledges nothing and can run on a server,** decided that day too. A stranger could have written to the coordinator and seen from the acknowledgment when the owner's computer is on (section 7). The user proposed to let the owner run the coordinator as a bot on a server, so that the group goes on without the owner (section 8). No posts go through the server, as they would in approach D, so the talk does not depend on it.

**What the review changed** (the user saw these and did not object): the list is part of the chan's key; members get only the reading key; one message carries a key change to everybody; invites come from the inviter's own address.

## 5. Keys

This section and the next say what the keys and the state are for. What a program has to read and write exactly, and the rules for the list, are in [docs/groups.md](../../groups.md), and test vectors go with it.

**The coordinator** is a Bitmessage address that speaks for the group and never changes. Its keys come from the owner's keys and the group's title, and nothing in them is random. So on any computer that holds the owner's identity the same title gives the same address. For c = 0, 1, 2, ... (4 bytes, big-endian):

    HMAC-SHA512(key = owner's signing key || encryption key,
                data = "ynotbit group coordinator v1" || T || c)

T is the title in UTF-8, brought to one form so that another way of typing it does not give other keys: Unicode's `NFKC_Casefold` (capitals make no difference, invisible characters are dropped), no spaces at the ends, one space for every run of them. "Friends" and " friends " give the same group. `v1` goes for good with Unicode 18.0, whose tables come with the library utf8proc **(my call)**, and a title may hold only characters which that version has. Otherwise a later version could give the same title another address, and the group could not be restored.

The first half is the signing key and the second the encryption key. The first c is taken that gives two valid keys and a version 4 address whose hash starts with a zero byte (the rule of `Protocol::channel`). The keys are worked out when needed and not stored, except in the file for a server (section 8). The title is no secret, and that does no harm: without the owner's private keys nothing can be worked out from it.

What follows from this:

- **The title is required.** It is given for good, a group cannot be renamed **(my call)**. Otherwise restoring would take remembering the very first title, while one that never changes is known to every member. The description and the `+name` can change. An app always shows the first title it has seen and ignores another one in a later state.
- **One owner and one title make one group.** The app does not let that owner make a second one with the same title.
- **A group made anew does not open to its former members.** The app may not know that there was a group with this title before. The coordinator's address is then the same. But the time the group was made, `created` (section 6), is in the keys of its chans, so those are new.

**The chan** is where the group talks. Chans are numbered 1, 2, 3, ... (the *nonce* of the user's design). A group has one chan at a time, for the chat and the posts.

- *Private, number n:* the same construction with the coordinator's two keys as the key and `"ynotbit group chan v1" || created || n || L || c` as the data. `created` is the time the group was made (section 6); it and n take 8 bytes each, big-endian. L is the SHA-256 of the members' addresses at the moment of the change, the owner's among them, sorted, each followed by a line feed. When a group is restored, this key is not worked out again but taken from the state. Members get the encryption key and the public signing key. The private signing key stays with the coordinator, so nobody else can post as the group.
- *Public, number n:* the same construction once more, with the coordinator's address as text for the key and `"ynotbit group open chan v1" || created || n || c` as the data. Everybody knows all of this, so anybody can work out both keys of the chan, read in it and write into it. The list says whose messages are shown.

**The chan of a public group follows from the group's address,** and the state does not name it. So a public group cannot pass off another group's chan as its own. A private group can, because its state carries the key of its chan, but it gains nothing by that: every command names its group (section 7), and a program takes a message only for the group that it names. A message cannot be moved either, because its signature covers the chan (section 3). Whoever copies a group with its title and its list gets a chan in which none of the real members has written (section 14).

**The list is in the key** because the owner may have two computers. If both go from 7 to 8 at once, one without Ben and the other without Carol, two lists give two keys. With the number alone they would share one key, and each removed person would get it from the other computer.

**The number goes up** in a private group when a member is removed, banned or leaves, when the owner presses *Change key*, and on every admission if the group hides its history; and in any group when the kind is switched. In a private group it also goes up when somebody was let in and is out again before any state had them, because whoever let them in may have given them the key already. Otherwise adding people keeps the chan, and so does a ban of somebody who is not a member.

## 6. The state

The state is the one record that says what the group is. The coordinator publishes it as a broadcast that lives 28 days, on every change and again every 14 days. The repeat has the same `rev` and byte for byte the same body, because a `key` still on its way names the state by its hash. Clients watch the coordinator's address as they watch a subscription, but the app files the record under the group and not in Subscriptions.

```json
{"app":"ynotbit","type":"group-state","version":1,"created":1797552000,"rev":17,"number":8,"kind":"private","closed":false,
 "requests":true,"name":"+friends","title":"Friends","about":"","wraps":"<base64>","box":"<base64>"}
```

- **`created`** is the time the group was made, in seconds, and never changes. By it a client tells a group made anew with the same title from the earlier one (section 5).
- **`restored`**, `{"rev":18,"sha256":"<base64>","next":1018}`, is there once the owner's app has gone on from a state that was no longer on the network, after a restore or a long silence (section 8). It names the newest earlier state that has reached the owner, by its `rev` and the SHA-256 of its body, and `next`, the first `rev` after the gap. Every later state carries it too. By it an app can tell that the group has gone on without a state it has: one that is newer than the state named there and does not carry the same `next`. It stands in the clear part, because a member who is missing from the old list cannot open the `box` **(my call)**.
- **Public groups add** `members` and `admins`. The list is open: anybody can see who may write in the group (decided by the user on 2026-12-22). `members` has 23 bytes for each member, in the order of the address hashes: address version, address hash and day of joining. `admins` is a list of addresses **(my call)**.
- **`owner`** is the owner's address, the two public keys that make it, and the owner's signature over `"ynotbit group owner v1"` || coordinator's address || `created` || owner's address. It stands in the clear part of a public group and in the `box` of a private one. An app opens no group without it, so nobody can make a group that names somebody else as its owner.
- **The day of joining** stands with every member, for the limits of the first week (section 10). It is 2 bytes, the days since 1970-01-01, big-endian: after the address hash in `members`, and after the key in the `box` of a private group. It comes from the time in the `add` that let the person in, and a new key or another kind does not change it. It is in the format from the start, because adding it later would break older apps.
- **A private group without a name** has `title` and `about` inside the box only.
- **`requests`** says whether strangers may ask to get in. When the owner turns it off, people come by invite only.
- **`door`**, optional, is the join form: a card of the mini apps design (section 7 of that document, which is not published yet), in the clear part. The form's checker script, if there is one, sits inside `box`, so a stranger never sees its rules **(my call, after the user chose cards and QuickJS on 2026-12-21)**.
- **`limits`** are the numbers of section 10: how much one person may write, how many people one admin may let in and remove in a day, and how often the key changes by itself. The owner sets them. They stand in the clear part of a public group and in the `box` of a private one. A new group starts with the defaults. The state always carries all the numbers, so other defaults in a later version change no existing group **(my call)**.
- **`box`** is JSON sealed with a random 32-byte content key (XChaCha20-Poly1305, a random 24-byte nonce in front). Private: the chan's reading key and public signing key, `owner`, the admins, the banned, whether newcomers see history, `limits`, and for each member 57 bytes: address version, address hash, compressed public encryption key, day of joining, and who let them in. Public: the banned and, in the order of `members`, who let each member in. Both kinds have `by` there, and `server` if a server runs the group (next two points).
- **`by`** says who let each member in and who banned each of the banned **(my call)**. It is a list of addresses with the owner first, and every member and every banned address has one byte in the `box` with a place in that list. With it the owner can still put out those whom an admin let in, and lift that admin's bans, when the statements have left the network.
- **`server`** is there when the coordinator runs on a server (section 8). It is the 8 random bytes that also stand in the file made for that server, so one program alone runs the group, and the owner's apps publish nothing as the coordinator. Strangers cannot open the `box`, so the state does not tell them that a server holds the group's keys. In a private group every member sees it in the details, because whoever runs the server can read the group **(my call)**.
- **`wraps`** gives the content key to those who may open the box: every member in a private group, the owner and the admins in a public one, and the coordinator in both, so that a program on a server can open a state without the owner's keys **(my call)**. It is one ephemeral public key E (33 bytes), then 48 bytes for each reader, in the order of these bytes, which does not tell whose they are **(my call)**. Reader i's 48 bytes are the content key under XChaCha20-Poly1305 with a zero nonce and the key SHA-512(`"ynotbit group wrap v1"` || E || P_i || x)[0..31], where P_i is the reader's public encryption key (E and P_i compressed, 33 bytes) and x the shared point's x coordinate. A reader tries each entry.
- The associated data of both is `<coordinator>:<created>:<rev>:<number>`.
- **`applied`** says which statements and orders of the owner (section 7) of the last 28 days this state has taken in or refused. Each has 8 bytes there, the first 8 of SHA-256(author's address as text || id), so nobody can use another's id to make that one's statement count as done. A statement stands there only if the owner refused it, or if applying it once more would change the members or the bans. One that is not listed counts as taken in too, if the state is newer and already shows what it asks for **(my call)**: otherwise a removal that a state has taken in would stand in the way of an `add` by another admin for 28 days. An `order` always stands there. There are at most 2000: if there are more, the oldest give way, and the app tells the owner **(my call)**. A new state is due also when it changes nothing but this list **(my call)**. The statements of a dismissed admin count for nobody and take no place. `applied` is inside the box of a private group and in the clear part of a public one. Beside it **`held`** lists in the same way those that wait for the owner because an admin went over a limit (section 8), at most 100 for each admin **(my call)**. A client's list is the state plus the statements that are in neither `applied` nor `held` and within the admins' limits.

The `limits` of a new group; `first` is the limit for a day in the first week:

```json
{"chat":{"hour":120,"day":1000,"first":100,"bytes":4096},
 "post":{"hour":5,"day":20,"first":3,"bytes":261000},
 "admin":{"add":50,"removePercent":10,"removeMin":20},"keyChanges":6}
```

A client takes a state when the coordinator signed it and it is newer than the one it has: a higher `created`, or the same `created` and a higher `rev`. If both numbers are the same, the state whose body has the lower SHA-256 wins, on every client alike. A client that was away reads all the kept states, oldest first, and so gets the key of every number it missed.

The owner's app publishes only after it has caught up with the network (section 12). If another computer's state won, it repeats its own outstanding changes on top, with the next `rev`. A change that is more than two days older than that state it does not repeat by itself, because the owner may have decided otherwise since, and shows it as not carried out **(my call)**. If its newest state is no longer on the network, it asks the members first (section 8, *After a long silence*).

**The owner's other computers:** with every state the coordinator sends the owner's address a message with the group's title. From it any computer that holds the owner's identity works out the coordinator's keys and checks that they make the address the message came from. It can then act as the coordinator too, unless the coordinator runs on a server (section 8). The title has to be typed only when that message is gone from the network (section 8, Restore).

## 7. Messages

Between people, as ordinary messages:

| Command | From, to | Carries | Lives |
|---|---|---|---|
| `invite` | owner or admin to a person | coordinator, title, name, kind, a token of 16 random bytes | 4 days |
| `accept` | the person to the inviter | coordinator, token | 4 days |
| `key` | the inviter to the person (private) | coordinator, hash and content key of the current state | 4 days |
| `request` | a stranger to the coordinator (private) | up to 500 characters, or the answers of the `door` form (at most 2000 bytes of JSON) | 7 days |
| `leave` | a member to the coordinator (public) | coordinator, id | 28 days |
| `owner` | the coordinator to the owner | coordinator, title | 28 days |
| `state` | a member to the coordinator, in answer to `group-recover` or when the group has gone on without this state | a state as it came from the network | 4 days |
| `order` | the owner to a coordinator on a server | coordinator, id, and what only the owner may change: the admins, the group's settings, its kind, an answer to what is waiting, *Undo*, *Change key*, closing the group | 28 days |

In the chan: `chat` (lives 7 days), `post` (28 days), and the *statements* `add`, `remove`, `ban`, `unban`, `hide`, `unhide`, `leave` (only in a private group), which live 28 days, and `asks`, which runs out with the request it passes on. The chan of a public group also carries `request`, a stranger's words to the owner and the admins, which lives 7 days.

- An `invite` is a letter with words and a last line `group: {"v":1,...}` (the trailer of `docs/bot-trailer.md`), so that 0.9.0 and PyBitmessage show something readable. It is not a chat: a chat that is read after its network life is refused (`Mailbox::storeChat`), and somebody who unlocks the app after a week would never see the invite.
- Every command names its group by the coordinator's address. One that names another group is ignored.
- Messages of groups do not appear in the Inbox, the Outbox or Sent. The group shows who is invited and has not answered yet.
- Everything else between people, and everything in the chan of a group of either kind, is `{"app":"ynotbit","type":"group","version":1,"cmd":...}`. A `chat` or `post` also has `sent`, `format` and `body`, and a `post` has a `subject`.
- A reply to a post is a post whose subject begins with `Re:`, as in chans today. It belongs to the newest earlier post whose subject is the same without `Re:` **(my call)**.
- `add` carries the person's two public keys, which must make their address, so the owner's app can wrap keys for them later.
- `asks` passes a request on to the admins of a private group. It carries the person's address and two public keys, their words or answers, the note of the form's check and the day the request runs out. So an admin can let the person in without having the request itself **(my call)**.
- `key` opens the box of the current state, which the coordinator signed and which holds the chan's key, the list and the admins. The newcomer's app then checks that the sender is the owner or an admin, and forgets the group if not.
- `group-recover` is a broadcast of the coordinator that asks the members for a newer state (section 8): `{"app":"ynotbit","type":"group-recover","version":1,"created":0,"rev":0}`, lives 28 days. The numbers name the newest state the owner already has. An app that has a newer one waits a random time of up to an hour and sends it with `state`, for one group at most once a day, so that an owner cannot keep the members' computers busy. If the coordinator has meanwhile said that it has that state already, or has published a new one, the app stays silent.
- When the group has gone on without a state that a member has (`restored`, section 6), the member's app waits in the same way and sends that state once, without being asked. The owner's app then publishes the next state at once, with the one that has arrived named in `restored`, and the others stay silent **(my call)**.
- A statement has an id of 8 random bytes and the time it was made, and it is known by its author, its id, this time and what it asks for. If a state neither lists it in `applied` nor shows what it did, the app of whoever made it sends it again in the current chan: at once when the number has changed, otherwise every 14 days. After a change of number an `add` goes out again together with a new `key`. So nothing an admin did is lost when the owner's computer was off for a long time. A `leave` to the coordinator and an `order` are sent again in the same way, every 14 days. Where statements go when a private group has become public meanwhile is in section 9.
- A late copy of an old `add` must not bring back somebody who was removed since. So a statement older than 28 days is not sent again once a newer state has come out, and the owner's app never applies the same statement twice.
- `hide` and `unhide` name a message by its id (section 10). They do not go into the state and are not sent again: a `hide` is written after its message and lives as long as any, so it is there as long as the message is. One that comes before its message waits for it. One `unhide` can name up to 100 messages.
- `invite`, `accept` and `key` ask for an acknowledgment and are sent again up to three times, as letters are. Nothing else asks for one. The coordinator acknowledges nothing, and it does not answer `getpubkey`, because its broadcasts carry its public key. Otherwise any stranger who knows its address could learn when the computer that runs it is on (decided by the user on 2026-12-22). `request` goes out once. `state` is sent up to three times, until a new state comes. The nickbot gets no acknowledgment either, so it sends its answer about a name up to three times.

## 8. What happens

**Create.** The owner picks title, optional name, owner identity (not a chan) and kind. The app works out the coordinator's keys and looks in the mailbox and among the broadcasts the node has kept whether there is such a group already. If there is, it offers to open or restore that one and asks for another title for a new one. If not, it publishes state 1 and, if there is a name, registers it from the coordinator's address. Before publishing, the app has to catch up with the network (section 12) and repeats the check: on a new computer the node does not know of the earlier group at first. The app then tells the owner that restoring takes the owner's identity and this title, and that only a backup of the mailbox keeps older messages.

**Restore on another computer.** It takes the owner's identity (a copy of the vault, or the same secret phrase) and the group's title.

1. While the last state and the `owner` message are on the network, the group appears by itself and nothing has to be typed. They live there for another 14 to 28 days after the old computer has gone silent.
2. Later the owner presses *Restore group* and types the title. It gives the coordinator's keys and address, but not the list of members. The members themselves give that back **(my call)**: the coordinator publishes `group-recover`, and their apps send the last state they have. It cannot be forged, because the coordinator itself signed it.
3. The newest state sent wins. The owner sees who sent it, its date and its list of members, and confirms or waits for a newer one. Somebody who was removed later can send an old state in which they are still a member, so the dialog advises waiting a day for other answers **(my call)**. Then the app reads the chan, adds what the admins have done meanwhile, and publishes the next state. Its `rev` is 1000 higher than the one sent, so that it also wins over states the owner has not seen.

This brings back the members, the admins, the bans, the chans and the name. Of what was written, only what is still on the network comes back: 7 days of the chat and 28 days of posts. The dialog shows the coordinator's address, which can be compared with any member's: a typing mistake in the title gives another address, and nobody answers there.

**After a long silence, or with an old copy of the mailbox.** The owner's app may not know that its last state is no longer the newest: another computer of the owner has gone on with the group, or the mailbox comes from a backup. Members would skip what it publishes, because their `rev` is higher, and the owner would take somebody for removed who is not. So if the newest state it has is no longer on the network (and the group is not closed; a closed group is not asked about), the app first asks the members with `group-recover`, as for a restore, and waits a day from when the first question was handed to the node, or until the owner presses *Go on*. A group restored by its title, which has never seen a live state in this mailbox, never goes on by itself and waits for the owner however long that takes **(my call)**. Until then the owner's changes and messages wait, because the group may have moved to another chan. Then the app goes on from the newest state it has, with a `rev` 1000 higher and with `restored`. If its last state is still on the network, so are all the newer ones, and the app finds them by itself.

**When a newer state turns up later.** A member comes back with a state newer than the one the group went on from. Their app sees that from `restored` (section 6) and sends it. The owner sees under Waiting who sent it, its date and what is different: who is a member, an admin or banned in only one of the two. *Take it over* goes on from the state that was sent and repeats on top of it all that has changed since; a computer of the owner can take it over only when it has the state the group went on from (the base) and the late state belongs to the same gap, else the owner compares the lists by hand **(my call)**. In a private group the next chan number is then higher than in either of the two. *Keep the list* changes nothing. If the state that was sent has a higher `rev` than the current one, the members have never left it, and the app takes it over by itself **(my call)**.

**The coordinator on a server** (proposed by the user on 2026-12-22). In the group's settings the owner chooses where the coordinator runs: in the app, as described so far, or on a server. On a server it works while the owner is away, for months if need be. A removal changes the key, requests to a private group reach the admins, and the state is repeated every 14 days. So the group also comes back on another computer of the owner by itself, however long the old one has been silent. A stranger learns at most that the server works. The details are **(my call)**:

1. *Save the file...* writes a file with the coordinator's two keys, the title, the last state and 8 random bytes that name this file. The app then publishes the next state with these bytes in `server` (section 6). The owner's keys are not in the file and cannot be worked out from it (section 5). The file is not encrypted, because the program has to start without anybody typing a password.
2. A program built on bmbot starts from this file and catches up with the network (section 12). While the newest state names its file, it does everything that this document has the owner's app do as the coordinator: it publishes the states, changes the key, applies statements, registers the name, passes requests on as `asks` and runs the checker of the join form.
3. The owner's apps publish nothing as the coordinator meanwhile. They can still open what is sent to it, so they show the same under Waiting. What only the owner may change goes to the coordinator as an `order` (section 7), and the program takes one from the owner's address alone. The owner adds, removes and hides in the chan, as the admins do.
4. *Run it here* takes the coordinator back: the app publishes the next state without `server`. The program stops when it sees that state. This works in the same way when the server is gone. For another server the owner saves a new file, and the program with the old one stops.

Before the file is saved, the window says: "Whoever gets into the server runs this group for good, because its keys cannot be changed. Whoever runs the server can read a private group. Your identity stays safe."

**Invite.** The inviter's app sends `invite` from the inviter's own address. The person sees a card with Join and Decline. The card of a public group says "Everybody will see your address", and that of a private one "The members will see your address. If the owner makes the group public, everybody will see it". If the person is already in another group with the same title, the card says: "You are already in a group with this title. This is another one." Join sends `accept`, which can be done for 14 days from when the invite arrived **(my call)**. The inviter's app checks that it comes from the invited address, that the token is known, unused and at most 28 days since the invite was written, that nobody has removed or banned the person since the invite, and that they have not left since they accepted it. Then it sends `key` if the group is private, and posts `add`. None of this needs the owner's computer, as long as a live state exists. If the group hides its history, no `key` is sent: the `add` makes the owner's app publish the next number, which has a wrap for the newcomer.

**Invites from strangers.** If the inviter is not a contact, the invite waits under Requests: no notification, no new contact, no pending subscription. At most 50 wait, and while there are 50, no more are taken: one more stays an ordinary letter. So does an invite to a group in which the person is on the list, one that was there before in a letter with other words, because people quote an invite below words of their own, and one that is among the letters already. Nobody's words may be lost. For the same reason the card shows the words of the letter, and it stays until the person removes it, also when its 14 days are over or another invite has let them in **(my call)**.

**One identity in a group.** One identity of a vault takes part in a group. Who has joined with the wrong one removes that card, which takes the answer back if it has not gone out yet, and joins with the other. An answer that has gone out still lets the first one in, so then the other one can join 28 days after the invite was written. Who has left a group joins with another identity once that has gone out **(my call)**.

**Open a group.** *Open a group...* on the Chats page takes a `+name` or the coordinator's address, which every group offers with *Copy address* in its details. For a `+name` the app asks the nickbot, and with the address it needs none. It finds the state among the broadcasts its node has kept and shows the title, the description and the kind, or only the kind if it is a private group without a name. *Read* makes the user a follower of a public group. Writing there takes *Ask to write*, and getting into a private group *Ask to join* (both below). If there is no state even after the app has caught up with the network (section 12), it says so.

**Ask to join, private.** The stranger's app reads the state (its broadcast also gives the coordinator's public key) and sends `request`. The window says that all members can read the words, because `asks` goes into the chan, and who will see the person's address, as the card of an invite does. When the state has a `door`, the stranger's app shows the form as a card, runs no code, and the request carries the answers; the owner's app runs the checker, if there is one, and puts the request under Waiting or under Set aside by the check (mini apps design, section 7). If the state already has a wrap for their address, as for a member on a new computer, the group opens at once. The owner's app lists it under Waiting and posts `asks` in the chan for the admins (one `asks` per person at a time while requests are on, at most 20 a day) **(my call)**. Whoever allows it sends `key` and posts `add`. While the owner's computer is off, requests wait. After 7 days they run out, and the person can ask again.

**Ask to write, public.** The person's words go into the group's chan as a `request`. The window says that everybody can read them, and that whoever is let in stands in the open list with their address. With a `door`, the form's answers go in its place, so every reader of the group can see them, and the form says so; the apps of the owner and of each admin run the checker themselves. Everyone else's app drops it, the apps of the owner and the admins show it under Waiting, and Allow posts `add`. Whatever else strangers write into the chan is dropped by every app.

**Many requests** (decided by the user on 2026-12-22, the details are **(my call)**). This holds for groups of both kinds.

- A request lives 7 days. No app takes one that lives longer, with 3 hours allowed for wrong clocks. When its time is over it leaves the list, and the person's app shows "No answer" with *Ask again*. Nobody is told that they were refused.
- At most 200 wait, one for each address: a newer one takes the place of the earlier one. While 200 wait, requests from other addresses are not taken.
- What the form's check sets aside stands in a list of its own, at most 200 too, and takes no place under Waiting.
- *Refuse all requests* empties the list and leaves the rest of Waiting as it is.
- The words are shown as plain text without links. They stay in the node's store and do not go into the mailbox, so nothing is deleted there when a request leaves the list. There is one notification, and the next one comes only after the list has been opened.

Asking costs no more than the network's usual work. So one computer can take the 200 places for a week with about 8 minutes of work, and for an hour with about one minute. Then the owner adds a question to the form or turns requests off, and invites go on working. A price that rises with the number of requests was turned down: on a busy day honest people would pay it too, and who gets in is for people to decide.

**Chat and posts.** Both wait until the app has caught up with the network (section 12), so that nothing goes to a chan the group has left. The app looks once more before it hands the finished object to the node: a post with pictures takes up to half an hour of work, and if the group has moved to another chan meanwhile, the app does the work again for the new one **(my call)**. What happens when the group has become public meanwhile is in section 9. By default a chat message holds up to 4 KB of text. For a longer one the app offers *Make it a post* and takes the text along. A post has a subject and up to 261,000 bytes. It is written in the letters' window, with pictures and files as in a letter **(my call)**.

**A link in the chat.** For each new post every app draws a card in the chat: the subject, the writer, the first line and *Open*, which goes to the post. The card is made from the post that has arrived, and nothing is sent for it. A folded post has no card. A reply has none either: the card of the post it answers counts it, "3 replies". A reply to a post the app does not have gets a card of its own **(my call)**.

**Hide.** The owner or an admin posts `hide` for one message. Every app folds it into one line, "Hidden by @ben", and no longer counts it as unread. Anybody can open it, and nothing is deleted. `unhide` brings it back **(my call)**. An admin cannot hide what the owner wrote **(my call)**. When an admin is dismissed, what their `hide` has folded stays folded, and one that arrives later does not count **(my call)**.

**Remove and ban.** The admin posts `remove` or `ban`. From then on no client shows what that person writes. A ban also folds what they wrote before, and beside that line stands *Delete them on this computer*. The app deletes nothing on its own. In a private group the owner's app waits 60 seconds for more removals, then publishes the next number. It does so by itself at most 6 times a day (section 10). After that, removals wait for the next day or for *Change key*, and the app tells the owner **(my call)**. Until then the removed person can still read, and every member's app says so above the input field: "@dave can still read until the key changes". The removed person's app sees a higher number without a wrap for itself and shows "You no longer receive this group"; what they have stays. A banned address is refused by every admin's app, and its requests are dropped, until somebody lifts the ban. A group bans at most 500 addresses. After that a `ban` only removes, until somebody lifts an older one **(my call)**.

**Leave** counts as a removal, except that an `add` made after it wins, so that whoever has left can be let in again at once **(my call)**. The owner cannot leave, only close the group. In a public group `leave` goes to the coordinator, and only the owner reads it. In the chan it would be a signed proof for everybody that this person was in the group, while the list is only the owner's word **(my call)**.

**Admins** are appointed and dismissed only by the owner, in the state. An admin cannot remove the owner or another admin, so two admins cannot put each other out **(my call)**. Of one author's statements about an address the latest counts; between two authors `remove` wins over `add`, until the owner's app has put them into a state. After that an `add` that the state did not know counts if it was made later than the removal. In a private group it puts in removals after the 60 seconds, and everything else within a day. An admin cannot lift a ban that the owner made **(my call)**.

**More than an admin may do in a day.** An admin may turn bad, or somebody may steal their computer. So the `add`, `remove` and `ban` of one admin count at once only up to the limits of section 10. What goes over them counts for nobody until the owner decides. The owner's app shows it under Waiting, "@ben removed 35 more people", with *Allow* and *Refuse*, and the next state carries the answer. *Allow* is for what has arrived by then, and not for what comes later **(my call)**. Somebody who was let in that way can read meanwhile, but not write. The admin's own app says beforehand what will have to wait.

**Undo what an admin did (my call).** The owner picks an admin and a day, and sees what the admin has done since: whom they let in, removed and banned, and what they hid. The day is the one on which this arrived, as with the limits, because the admin writes the times in it. Single lines can be left out. *Undo* brings the removed people back with the day of joining they had, puts out those who were let in, lifts the bans and shows the messages again. Whoever has also left, or was put out by somebody else as well, stays out. Nobody needs a new invite: after a removal the person's app goes on listening for the group's states for 28 days. The app also offers *Undo* when the owner dismisses an admin.

**Everybody sees it (my call).** The chat shows a line for every admission, removal and ban, for new limits and for a change of kind: "@ben removed @dave".

**Close.** The owner publishes a last state with `closed`. What was written stays in everybody's mailbox, and nobody can write any more.

## 9. Switching the kind

Both ways the group moves to the next chan number. A chan is never converted from one kind to the other.

- **Private to public.** Anybody can work out the keys of the new chan (section 5). The old key is never published, because any ynotbit user could open up to 90 days of earlier messages with it. All members move at once, and the app does not ask them (decided by the user on 2026-12-22, at least for the first version). The owner decides for everybody, so the dialog says: "Anyone will be able to read the title, the description and everything written from now on, and see who wrote it. Everybody will see the addresses of all members, also of those who have never written, and this cannot be undone. The members are not asked. What was written before stays private." The dialog shows the list that becomes open, and the owner can first take people off it, as in the other direction **(my call)**. Every member sees a line in the chat, "The group is public now: anyone can see your address in the list and read what you write". Until they have written something, it also stands above the input field **(my call)**.
- **Public to private.** The new chan has a secret key, wrapped for every member. The owner's app knows the members' public keys from the `add` statements and from what they write. A missing one it asks for on the network (`getpubkey`). Until it comes, that person stays on the list and cannot read yet. The next state after that lets them in, an hour later at most **(my call)**. Followers see "This group is now private" and can ask to join. In a public group the list says who may write, in a private one also who may read. So the owner first sees the members, the newest at the top, and can take people off the list. A private group holds 200 (section 15), so a larger list has to be made shorter. Whoever is taken off sees what the followers see **(my call)**. The dialog says: "Earlier messages and posts stay public."

**What was written in private stays private (my call).** After the switch to public:

- A message from the time before does not go into a public chan by itself. If it was still waiting, it stays where it is, marked "Not sent: the group is public now", and goes out only if its writer presses *Send*.
- An admin's statements from the time before do not go there either, because they name people. The admin's app sends them into the former private chan for 7 more days, where the owner's app still reads them (section 10). After that it asks the admin to do it again.
- *Reply* to an earlier post opens a new post, without the subject and the text of the earlier one. An ordinary reply quotes the whole post and would publish it.

A later version can ask the members without a change of the format: somebody who has not answered yet is simply not on the open list, and is a follower until then.

The coordinator's address, the name, the members, the admins and the bans stay the same.

## 10. What a client does with an object from the chan

1. Its id is the SHA-256 of the signed bytes. If the id is known, drop it: it is a re-sent copy.
2. If the sender is the chan itself, drop it: it is anonymous.
3. It must be in the current chan, or in an earlier one and expire soon enough after the group left that chan: within 14 days for a chat message or a request, within 35 for a post or a statement. That is the life of each, 7 or 28 days, and 7 days more in which members may notice the change. What counts is the signed expiry and not the day the message is read, so somebody who unlocks the app after three weeks loses nothing.
4. A statement counts only from the owner or an admin (`leave`: from the person themselves; `asks`: from the owner or the coordinator).
5. The newest list decides. A message from somebody who is not on it is dropped, except the coordinator's `asks`. What a former member wrote while still in the group, going by its `sent`, is folded: one line for each day, "@dave, no longer in the group: 3 messages". It is not stored, as with what goes over a limit, because nobody can check the time. In a public group the owner's and the admins' apps also take requests into Waiting (section 8, *Many requests*; none while requests are off).
6. A message over its writer's limit is folded, as described below.
7. Anything else is stored, counted as unread and shown.

Of a dropped message only the object's hash, the sender and the day are remembered, for the newest 20,000 (about two weeks at the rate of 2026-12-18). When somebody is added, the app reads their messages again from the node's store, so a message that arrives before its author's `add` is not lost.

**Limits for one person.** They hold for everybody, the owner and the admins too. These are the defaults, and the owner can set other numbers for the group.

| One person may write | In the chat | Posts |
|---|---|---|
| in an hour | 120 | 5 |
| in a day | 1000 | 20 |
| in a day, in the first week after joining | 100 | 3 |
| size of one | 4 KB of text | 261,000 bytes with pictures and files |

- The limits of the first week do not hold for the owner and the admins **(my call)**.
- What goes over a limit is not stored, not counted as unread and not announced. For each person and day there is one line, "@dave: 340 more". Opening it reads that day again from the node's store, as long as the node has it.
- The writer's own app counts too. It does not send what the others would fold, and it says when there is room again **(my call)**. That is ten minutes after the full hour or day has ended, because the clocks of others can be slow.
- A message counts for the time it gives itself, `sent`. That time is never taken as later than the arrival, and never as earlier than the expiry minus 7 or 28 days. So a computer that was off for a week counts like one that was on **(my call)**. Hours and days are those of UTC.
- Whoever gives false times can use up the limits of past days at once, 7 days of chat and 28 days of posts, and no more than that. They can also place a message above an answer that is already there. The first version leaves it at that, because the writer is known by their address and can be removed (decided by the user on 2026-12-22).

**Limits for one admin.** They do not hold for the owner. These are the defaults too.

| One admin may in a day | |
|---|---|
| let in | 50 people |
| remove and ban | a tenth of the members, but at least 20 people |

- The day is the one on which the statement arrived, in UTC. A statement also carries its own time, but a thief could date it back and use up the limits of 28 days at once **(my call)**. What was dated back so far that it is too old for the next state still counts against that day.
- In a group of up to 20 people the defaults let one admin remove everybody in a day. *Undo* repairs that, and the owner can set a smaller number.

**The key of a private group changes by itself** at most 6 times a day by default. Otherwise a bad admin could keep the owner's computer busy: one change costs up to 3 minutes of work (section 15). With 0 it does not change by itself: a removal waits for *Change key* or for the next state, which comes after 14 days at the latest **(my call)**. In a group that hides its history every admission changes the key, so there a newcomer may have to wait for the next day **(my call)**.

**The owner changes the numbers** under *Limits* in the group's settings. This publishes a new state, and the key stays. An app goes by the newest state it knows. The new numbers hold for what it reads from then on; what is stored stays, and what is folded stays folded. A number can go from 0, which means none, to ten times its default. The share of the members goes up to 100 %, a chat message up to 16 KB, and a post up to 261,000 bytes, because more does not fit into a network object. Apps take a higher number as the highest allowed, so neither a slip nor a bad owner can make a group that floods its members **(my call)**.

**When the key of a private group has leaked.** Whoever has it can read, and can send messages into the chan. But every message is signed, and nobody can sign for another's address, so step 5 drops it on every member's computer. The owner's app watches for this. If somebody who has not been a member under this number writes into the current chan and is still not on the list after a day **(my call: an `add` may come late)**, it says "The key has leaked: an outsider writes into the chan" and offers *Change key*. It says so once for each chan number and changes nothing on its own. Somebody who only reads is not noticed, and nobody can tell who passed the key on. If that member stays in the group, they get the next key too.

A message is placed by `sent`, within the same bounds as for the limits **(my call)**. Messages make no contact and no pending subscription. A name shown beside a message is the contact's name, the nickname or the name made from the address, never one the sender chose. If two people in a group have the same name, both are shown with the end of the address **(my call)**.

## 11. Names

- `+name`, no suffix, with the grammar of the other nicknames, ignoring case like `@`. One more value of `Sigil` in `nickbot/internal/nick/nick.go` and `bmclient/include/bmc/nickbot.h`, and new lines in `nickbot/testdata/nick_cases.txt`.
- The name belongs to the coordinator's address, so neither switching the kind nor restoring the group on another computer touches it.
- nickbot returns `+` names only for `/address +name` and for `/search` with the `+` prefix. `/search` without a prefix and `/nickname` leave them out, or 0.9.0 would lose the whole answer.
- The operator's seed file keeps `+bitmessage`, `+general` and `+ynotbit` free. That nickbot is deployed before any client with groups is released.
- When the owner changes the name or gives it up, the dialog says: "Anybody can take +friends at once, and people who use the old name will then find that address." The nickbot does not keep a name for its former holder.
- The app never looks a name up on its own. Until a nickbot has confirmed the name to this user, it stands with a "?" in the invite, in the list of chats and in the group's details. A click on the "?" asks the nickbot.
- After joining, the app knows the group by its coordinator's address. If a nickbot later gives another address for the name, the app says so and changes nothing.

## 12. Changes in the engine

1. **Acknowledgments: fixed on 2026-12-18, ahead of the rest.** `Delivery::scan` published the acknowledgment object a chan message carried. In a group, a member could have used that to find which nodes, and so which IP addresses, belong to the others. Nothing is published for a message to a chan any more, and nothing may be for one to a group or to its coordinator. PyBitmessage skips it for chans too.
2. **Group keys beside the identities.** The scan also tries the reading keys of open groups (the current number, and an earlier one on objects whose expiry lets them belong to it, section 10) and the coordinator keys of own groups. The keys of a group are not vault identities and do not change the identities' fingerprint, so a key change does not restart the whole scan. The coordinator, which is no vault identity either, must still be able to send (states, `group-recover`, the chat that registers the name) and to receive (requests, a `leave` from a public group, the states sent back, the nickbot's answer). It publishes no acknowledgment and does not answer `getpubkey` (section 7).
3. **A pass for one key.** A new key is tried on the kept messages alone, with its own cursor, in small slices like `catchUpBroadcasts`.
4. **Catching up with the network.** Today the app takes itself for up to date when it has read its own node's store to the end (`upToDate` in `bmclient/src/client.cpp`). Right after a start or a sleep that says nothing, because the node has not asked anybody yet. A connection does not say enough either: a peer counts as connected right after the handshake and sends the list of its objects some seconds later. So the node counts the outgoing peers that have sent their list since they were connected, and writes the number into `status.json`. Incoming ones do not count, because anybody can connect to the node, somebody who was removed included. After a sleep the node closes its connections and makes new ones. It knows a sleep by the clock: more than a minute has passed between two of its ticks, which come once a second. For a minute after that, a connection that fails is not held against the address, because the computer's own network may not be back yet; on that Mac it once took 25 seconds **(my call)**. The app has caught up with the network when three things hold:
   - 3 such lists have come, or 2 minutes have passed since the first. A long list can come in pieces, as ynotbit's own nodes send it, and counts with its last one. A peer that has sent nothing 2 minutes after the connection has nothing to offer, as in a new private network, and counts too **(my call)**;
   - what those peers have listed is here. When enough lists have come, the node writes down once what it does not have yet of what its outgoing peers named, and waits until all of that has come, or none of it has for two minutes **(my call)**. A minute is too short, because a peer that does not answer is given 45 seconds before another one is asked. What is listed later is new and comes by itself, so it is not waited for;
   - the node's store is read to the end.

   The node judges the first two itself and writes the answer into `status.json` too (`caught_up`), because only the node sees every change: an app that is busy for some minutes would not notice that all connections were lost and made again meanwhile **(my call)**. What has been downloaded but is not in the store yet counts as left to download. Once the node has caught up, it stays so until the count of lists starts again: what is new from then on comes by itself. A node whose clock is more than an hour and a half away from those of its peers has not caught up either, because its states and messages would carry a wrong time. It writes into `status.json` how far the clock is off (`clock_off`), so that the app can ask the user to set it **(my call)**.

   A status older than 10 seconds does not count, and when the last outgoing connection is lost, the count of lists starts again. Until the app has caught up, everything that goes into a chan waits, and so do states and `key`. What goes to the coordinator does not wait, because its address never changes.
5. **Groups in the mailbox:** the group, its keys, the last state as it came, an earlier one the group has gone on without, its list, its chat and its posts, the counts of what was folded over the limits, the invites sent, the owner's outstanding changes and the Waiting list, which holds of a request only its object's hash, the address, the day it runs out and the answer.
6. **An object that cannot be read is left out for good.** Before the app reads the contents of a group's object, it notes which one it is. If it crashes there, it leaves that object out at the next start. So one broken object cannot bring down every member's app again and again.
7. All of it but the node's part of 4 in `bmclient`, without Qt, so that the coordinator on a server (section 8) runs the same code as the one in the app.

## 13. In the app

Groups live on the Chats page, in the same list as chats, one row for each. An open group has two tabs, **Chat** and **Posts**. The sketches show what is there, not how it looks; the look follows the Chats page.

```
Chats                 [Open a group...] [+ New group]
  lock   +friends       ben: see you at 8        3
  globe  +bitmessage    ben: at last!           13
         @dave          thanks!
  Requests (1)

+bitmessage              [ Chat 12 ]  [ Posts 1 ]              [...]
  carol   who has tried 0.9.1?                                 12:31
  dave    yes, it flies                                        12:33
  +- Post ----------------------------------------------+
  | 0.9.1 is out                              3 replies |
  | @alice*: Acknowledgments are fixed, and ...         |
  +---------------------------------------------[Open]--+      12:40
  ben*    at last!                                             12:41
  @mallory: 340 more                                          [Show]
  [ Write a message...                                  ]     [Send]

+bitmessage              [ Chat 12 ]  [ Posts 1 ]  [New post]  [...]
  Re: 0.9.1 is out    @dave   13:10  |  0.9.1 is out
  Re: 0.9.1 is out    @carol  12:55  |  @alice*, 12:40
  Re: 0.9.1 is out    @ben*   12:52  |  Acknowledgments are fixed, and ...
  0.9.1 is out        @alice* 12:40  |
  How to run a node?  @carol  11:05  |  [Reply]

New group
  Title    [ Bitmessage talk ]   for good: it is what restores the group
  Name     [ +bitmessage     ]   optional, registered with /nickbot
  Owner    [ @alice        v ]
  (o) Private   only members read and write
  ( ) Public    anyone reads, members write
  [Restore group...]                 [Cancel] [Create]

Restore group
  Title       [ Bitmessage talk ]   the same as when it was made
  Owner       [ @alice        v ]
  Coordinator BM-...                members see the same address
  Newest list 12 December, 214 members, sent by @carol         [Show]
                                     [Cancel] [Restore]

Coordinator of "Friends"
  (o) In this app   works while this computer is on
  ( ) On a server   the group goes on while you are away
  Whoever gets into the server runs this group for good: its keys cannot be changed.
  Whoever runs the server can read a private group. Your identity stays safe.
                                     [Cancel] [Save the file...]

About +bitmessage    Public, 214 members, owner @alice   [Add people] [...]
  Address BM-...     updated 20 December                 [Copy address]
  Waiting (3)                                      [Refuse all requests]
    Quiet Amber Heron  "I write a client, may I join?"  [Allow] [Refuse]
    @ben removed 35 more people today           [Show] [Allow] [Refuse]
    @carol sent a newer list, of 12 December    [Show] [Take it over] [Keep]
  Members
    @alice    owner
    @ben      admin    [Dismiss] [Undo...]
    @carol             [Make admin] [Remove] [Ban]
    @erin     added, has not written yet   [Make admin] [Remove] [Ban]
  [...] public:  Edit description and name, Limits, Switch to private,
                 People can ask to write [x], Coordinator, Close group
  [...] private: Edit description and name, Limits, Switch to public,
                 People can ask to join [x], New members see earlier messages [x],
                 Change key, Coordinator, Close group

Limits of +friends
  One person may write          in the chat   posts
    in an hour                  [  120 ]      [   5 ]
    in a day                    [ 1000 ]      [  20 ]
    in a day, first week        [  100 ]      [   3 ]
    size of one, KB             [    4 ]      [ 255 ]
  One admin may in a day
    let in                      [   50 ]  people
    remove and ban              [   10 ]  % of the members, at least [ 20 ]
  The key changes by itself     [    6 ]  times a day at most
  [Defaults]                                 [Cancel] [Save]
```

- In the group's details every member sees its title and the coordinator's address. The owner needs them when restoring the group, and with the address others open it (section 8). The day of the last state stands beside them. After 21 days without a new one a line above the group says: "The owner has been silent for 3 weeks. In another week nobody new can join."
- *Posts* has the list, the reader and *New post*, like the Channels page. *Open* on a card in the chat goes there.
- The number in the group's row counts both parts, and each tab shows its own.
- For the owner and the admins the menu of a message has *Hide for everyone*.
- Only the owner can change *Limits*. Every member sees the numbers in the group's details.
- *Coordinator* shows where the coordinator runs. If it is a server, the owner's app shows the day of the last state. After 15 days without a new one it says that the server is silent and offers *Run it here*. In a private group every member sees in the details that a server runs it.
- When the key has leaked, the owner sees a line with the warning and *Change key* above the group.
- A follower of a public group sees *Ask to write* in both tabs, where the composer would be.
- While the app is catching up with the network (section 12), the user can write as always. The message appears at once with the mark *Waits for the network* and goes out by itself.
- Followers get counts and no notifications. Members get both, and can mute the chat, the posts or one person **(my call)**.
- The owner and the admins have a mark beside their names, in the chat and in the posts (`*` in the sketch).
- *Added, has not written yet* stands beside a member or an admin from whom this app has read nothing in the group. The list is only the word of whoever runs the group, and a signed message is the proof that a person takes part. On a new computer the note stays until that person writes again **(my call)**.
- In a public group everybody sees the whole list of members, those who only read included.
- Deleting an identity that owns an open group warns first.
- Every new text goes into all ten translations (the `translations` test asks for it).

## 14. What can go wrong

| Case | What happens |
|---|---|
| Two computers of the owner remove two people at once | Two lists, two keys. One state wins, the other computer repeats its change, and the next number has neither person. |
| The owner's computer is off | Talk, invites and hiding go on. Nobody can be shut out of reading, and private requests wait for up to 7 days. After 21 days without a state the members see a line about it, and after 28 nobody new can join. With the coordinator on a server (section 8) all of this goes on, and only what the owner alone decides has to wait. |
| A stranger writes to the coordinator to learn when the owner's computer is on, and which one it is | The coordinator acknowledges nothing and answers no `getpubkey` (section 7). Its states still come from the computer that runs it: whoever minds that uses Tor or a server. The owner's own address acknowledges letters as every address does, and in a public group it is open. |
| The server with the coordinator is gone | The group goes on like one whose owner's computer is off. After 15 days without a state the owner's app says so and offers *Run it here* (section 8). |
| Somebody breaks into the server | They have the coordinator's keys and run this group for good, because the keys cannot be changed, and they can read it if it is private. The owner makes another group with another title. The `+name` stays with them until the nickbot's operator takes it away. The owner's identity and their other groups are safe. |
| The owner loses the keys of their identity | The group stays as it is while the owner's computer is off, but for good: without the keys the title gives nothing. With the coordinator on a server the group goes on, but what only the owner decides can no longer change. |
| The owner loses the computer but not the keys | They restore the group on a new one. For the first 14 to 28 days it is found by itself, later it takes the title and at least one member who comes online (section 8). Without a backup of the mailbox, chat older than 7 days and posts older than 28 do not come back. |
| While a group is being restored, somebody sends an old state, such as a removed person who is still a member in it | The newest state sent wins. The owner sees who sent it, the date and the list before anything is published, and can wait for other answers. If a newer state turns up later, the owner sees what is different and decides (section 8). |
| The owner opens an old copy of the mailbox | While the last state in it is on the network, the newer ones are there too, and the app finds them. After that it asks the members first, and waits a day or for the owner's press (section 8). |
| The owner makes a group with a title they have used before, and nothing of the earlier one is left on the network | The coordinator is the same but `created` is new, so the former members can read nothing until they are invited. Their apps show "You no longer receive this group". |
| A member is away up to 28 days | They find the states by tag and get every key they missed. The posts are still on the network, chat older than 7 days is not. |
| A member is away longer | They find the group if the owner's app has repeated the state in the last 28 days. |
| A member's computer slept, the chan has changed meanwhile, and the member writes right after waking it | The message waits until the app has caught up with the network (section 12) and goes into the new chan. A state of the last minute or two may not have arrived yet. Then the message goes into the former chan: the members still see it, and the removed person can read it too. |
| A member leaks the chan's key | The outsider can read, but no member's app shows or stores what they write. When they write, the owner's app says that the key has leaked (section 10). *Change key* ends the reading. If the member who leaked it stays, the next key can leak too, until they are removed. |
| A member's own keys are stolen | The thief writes as that member, and nobody can tell them apart. The limits hold, and an admin removes or bans the address. The member comes back with a new one, by invite. |
| A member floods the group | What goes over the limits is one folded line a day. An admin hides single messages, removes the person or bans them. |
| A newcomer joins a private group | They can read what their own node kept under the current key, up to 90 days. If the owner turns *New members see earlier messages* off, every admission changes the key and needs the owner's app. |
| The owner makes a private group public, and a member did not want that | The member was not asked (section 9), but the card of the invite said that this can happen. Everybody now sees their address in the list. Nothing from before is opened. They can leave by a message that only the owner reads, so nothing with their signature gets into the open chan. Whoever has kept a state from that time can still see later that they were in the group. |
| A spammer takes the addresses from the open list of a public group | Nothing stops letters to them, just as today to those who write in chans. The card of the invite says beforehand that everybody will see the address. |
| An admin turns bad, or somebody steals their computer | In a day they can let in 50 people and remove a tenth of the members (at least 20), unless the owner has set other numbers. The rest waits for the owner, who dismisses them, undoes what they did with one button and changes the key. |
| Spam made of requests | One computer can take all 200 places in a few minutes. The form's check sets junk aside, where it takes no place, *Refuse all requests* empties the list, and the owner can turn requests off. Invites go on working (section 8). |
| Spam into a public group's chan | Every app reads it once and drops it. Nobody sees it, the owner and the admins included. |
| Somebody makes a twin of a public group, with the same title and the same people on its list | It has another address and so another chan. What these people wrote in the real group cannot be shown there (section 5), and the list says "added, has not written yet" beside them. It cannot name somebody as its owner who has not signed for it (section 6). |
| Somebody looks for an address whose made-up name is the same as an admin's, which takes a few minutes | Only the admin has the mark, and both names are shown with the end of the address. |
| Somebody knows a private group's coordinator address | They see when the group changes and how many members it has, and the title if the group has a name. Without a name the address stays among those invited. |

## 15. Cost

Calculated with the app's proof-of-work formula, on 8 CPU cores at 0.77 million hashes a second each (measured in October). A GPU is faster.

| | Time |
|---|---|
| Chat message of 200 characters, 7 days | 3 s |
| Request to get in, 7 days | 3 s |
| Post of 1000 characters, 28 days | 20 s |
| Post of 261,000 bytes with pictures, 28 days | 27 min |
| Statement | 10 s |
| State, private, 10 / 50 / 200 members | 28 s / 63 s / 3 min |
| State, public, 50 / 200 / 1000 members | 26 s / 55 s / 4 min |
| For comparison: separate notices to 50 members | 14 min |

A post costs six times what a chan letter of the same size costs today, because it lives 28 days and not 4.

Limits **(my call)**: 200 members in a private group, 1000 in a public one, 10 admins, 500 banned addresses, a title of 64 characters, an *about* of 500. When `applied` and `held` are full as well, a state has about 100 KB and costs about 10 minutes. A network object holds 256 KB, so there is still room for the join form. What one person may write is in section 10.

## 16. Testing

- Fixed test vectors for the coordinator, the chans of both kinds, the owner's signature, the wraps and the box, in files that another implementation could use. Among them one title written in several ways (capitals, composed letters, extra spaces, invisible characters) with one and the same coordinator address. A title with a character that the chosen version of Unicode does not have is refused.
- Restoring on an empty second node. The group is found by itself while the state is on the network. When it is gone from there, the group is found by the title and a member's answer. An old state from a removed person loses to a newer one. A group made anew with the same title cannot be opened by a former member.
- A group that has gone on from an old state. A member with a newer one comes back two months later, and their app sends it once. Apps that have the same state or an older one send nothing. After *Take it over* the list is that of the newer state with all that was changed since, and a private group is in a chan that neither of the two has used. With a copy of the mailbox 40 days old, the owner's app publishes no state and writes nothing into the chan until a day has passed or *Go on* is pressed. With one 10 days old it finds the newer states by itself.
- The rules as a pure function: states and statements in, the list and the decisions out. Cases: equal `rev`, an old state, `remove` against `add`, an admin against an admin, a statement from a dismissed admin.
- Several clients on local nodes: join with the owner off; removal, after which the removed client cannot open the next chan; a member who misses two numbers; two owner computers at once; an `add` the owner's app missed, which is sent again so that the newcomer stays in; an old `add` that comes after a `remove` and brings nobody back; a client that unlocks after three weeks and shows what was written under every number in between.
- Catching up with the network. A client sleeps, the owner removes somebody, and the chan changes. What the client writes in the first second after waking goes into the new chan, and nothing goes into the former one. A node whose peers are connected but have sent no list has not caught up. With a single peer the app goes on 2 minutes after that peer's list. When the chan changes while the work for a post is under way, the post comes out in the new chan only.
- The switch in both directions. One test proves that a client with only the public state cannot open any earlier private message. Nothing from the private time gets into a public chan: a message that was waiting is marked "Not sent", an admin's statement went only into the former private chan, and a reply to an earlier post has neither its subject nor its text. Only the owner's app reads a `leave` from a public group. A public group of more than 200 members does not become private until the owner has made the list shorter.
- The open list. A client that only follows a public group shows the same members, admins and days of joining as the owner's app, and cannot open the bans and who let in whom. The dialog of the switch to public shows exactly the addresses that then stand in the state.
- A message sent again with a new nonce appears once. A message as the chan, and one from outside the list, do not appear and are not stored.
- A client that was off while somebody was removed shows what that person wrote before as one folded line a day and stores none of it. What they write after the removal appears at no client.
- An invite from before a removal does not bring the person back. A ban of somebody who is not a member keeps the chan. The 51st invite from a stranger stays a letter, as does an answer that quotes an invite, and a second `group-recover` on the same day gets no answer.
- Requests: while 200 wait, one from another address is not taken. One that the form's check has set aside takes no place. After 7 days a request leaves the list and the person's app offers *Ask again*. One with a longer life is not taken at all. *Refuse all requests* leaves an admin's waiting removals where they are.
- A statement with the id of another author's statement does not make that one count as done. The repeat of a state has the same body, and a `key` sent before it still opens it. A state with 1000 members, 500 bans, and `applied` and `held` full goes out.
- Random and damaged data (fuzzing) for everything that is read: the state, the box, each command, the last line of an invite. An object that crashes the app is left out at the next start, and what comes after it is read.
- A group opens by its address with no nickbot on the network.
- Limits: of 121 chat messages one person sends in an hour, 120 show and one is folded; of 6 posts, 5 show. A computer that was on and one that catches up a week later fold the same number. In the first week 3 posts a day show, later 20. A message with a false time takes a place in the day it names, and no day takes more than its limit.
- An admin's limits: in a group of 100, the 51st admission and the 21st removal of a day count at no client until the owner allows them, also when the statements carry earlier dates. After *Undo* the list is what it was, those who came back have everything written meanwhile, and nobody needed a new invite.
- New numbers: after the owner lowers a limit, every client folds by the new one, and what it has stored stays. A number above the highest allowed counts as the highest allowed.
- `hide` folds a message for everybody, also when it comes before the message, and `unhide` brings it back. A ban folds all that the person wrote, and nothing leaves the mailbox until *Delete them on this computer* is pressed.
- A post shows one card in the chat, and after three replies the card says "3 replies". A folded post has no card. Nothing is sent for a card.
- A twin: a public group with the same title and the same people on its list shows nothing of what they wrote in the real one, also when somebody encrypts their messages again for the twin's chan. A state without the owner's signature, or with one made for another coordinator, opens at no client.
- An outsider with a leaked key writes into a private group. No member's app shows or stores anything, and after a day the owner's app warns, once. After *Change key* the outsider cannot open the next chan.
- 0.9.0 and PyBitmessage show an invite as readable text, and the nickbot search of 0.9.0 still works when `+` names exist.
- A chan or group message with an acknowledgment is not answered, and neither is one to the coordinator, in the app and on a server. A `getpubkey` for the coordinator gets no answer.
- The coordinator on a server. The program opens the state with the coordinator's keys alone and does nothing until a state names its file. From that state on the owner's app publishes none. With the owner's app closed an admin removes somebody, and the removed client cannot open the next chan. An `order` from the owner changes the limits, and one from anybody else changes nothing. After *Run it here*, or when a new file has been saved, the program stops, also when it was off at that moment and is started later. The clear part of a state does not tell that a server runs the group.

## 17. Order of work

Each step gets its own plan and can be merged alone.

1. The acknowledgment fix. Done on 2026-12-18.
2. nickbot learns `+` and is deployed, with the names reserved. Done on 2026-12-22.
3. Keys, state, rules and limits in `bmclient`, with test vectors. Nothing is sent. Done on 2026-12-23.
4. The engine: catching up with the network, group keys, the pass for one key, storage, all messages, restoring. Tested without a window. What the node does for catching up can be merged ahead of the rest, because after a sleep it should bring ordinary mail sooner too. Done on 2027-01-01.
5. Private groups in the app: making, opening and restoring a group, inviting, asking to join, admins and Waiting, the chat, the posts, the link between them and the limits. Done on 2027-01-01.
6. Public groups in the app: following, asking to write, and the switch. Done on 2027-01-02.
7. The coordinator on a server: the file, the orders, and a program built on bmbot. The format has `server`, `order` and the coordinator's own wrap from step 3 on. bmbot has its own node, reads its keys from a file, and sends and receives letters and chats. It still has to learn broadcasts and groups. Done on 2027-01-02.
8. The join form (`door`), once the cards of the mini apps design are there (its steps 1 and 2); the checker needs its steps 3 and 7 too. Until then a request carries plain words, and against junk there are *Refuse all requests* and the switch that turns requests off.

Later: groups in the local API and MCP, files in the chat, joining with another identity, asking the members before a private group becomes public.

## 18. Left to the builder

Table layouts, class and file names inside `bmclient`, how the slices of work are timed, the exact words of messages and dialogs beyond those quoted here, and icons.
