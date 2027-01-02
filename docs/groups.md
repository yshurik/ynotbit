# Groups: the format and the rules

A group is a place to talk where somebody decides who may write. This document says what a program has to read and write to
take part: the keys, the state of a group, its messages, and the rules by which every member's program comes to the same list
of members. What groups are for, and why they are made this way, is in
[the design](superpowers/specs/2026-12-18-group-chats-design.md).

ynotbit implements the format and the rules in its core (`bmclient/include/bmc/group_*.h`), the full engine in `bmc/groups.h`,
private and public groups in the Qt desktop app, and the headless server coordinator daemon (`group_coordinator`, built on
`bmbot`).

Two files of test vectors go with this document, and a second implementation in Python that makes them. See
[Test vectors](#test-vectors).

## Words

- The **owner** is the address a group belongs to for good.
- The **coordinator** is the address that speaks for the group. Its keys come from the owner's keys and the group's title.
- A **member** is an address on the group's list. The owner is one, and so is every **admin**.
- The **chan** is the address the members write to. It has a number, and a new number means a new chan.
- The **state** is the broadcast in which the coordinator says what the group is.
- A **statement** is a message in which the owner, an admin or a member who leaves asks for a change of the list.
- The **tag** of a statement or an order is the first 8 bytes of SHA-256(its author's address as text || its id).

A group is **private** (only members can read) or **public** (anyone can read, members write).

## How things are written

- Every document is JSON (RFC 8259) in UTF-8. Read it whatever the order of its members. Ignore members you do not know, and
  those that you know in a place that is not theirs. Of two with one name the last counts. If a member you do know is missing or
  is not what this document says, do not believe the document at all.
- Bytes stand in base64 with the standard alphabet and its padding, with nothing else in between and no bits left over that are
  not 0.
- An address is written as Bitmessage writes it, `BM-...`, version 2, 3 or 4, stream 1. In the `members` and `banned` of a state it
  takes 21 bytes: the version, then the 20 bytes of the hash.
- A list of addresses is an array of texts. All other lists are one text in base64, with their entries one after the other.
- A public key has 33 bytes (compressed, secp256k1), a private key 32.
- Numbers are whole, however they are written: `17`, `17.0` and `1.7e1` are one number. `sent` and `time` are milliseconds since
  1970-01-01 UTC, every other time is in seconds. These and `created`, `rev` and `number` go from 1 to 2^53 - 1. A day is a UTC
  day, counted from 1970-01-01.
- *Blank* means empty or of nothing but white space (Unicode's `White_Space`).
- `||` puts bytes one after the other. Words in quotes are ASCII without anything at the end. A number in a key or a signature
  is big-endian.

ynotbit writes compact JSON with the members in the order of the tables below.

## The title

A title has 1 to 64 code points. It holds no control character, no line or paragraph separator, no private character and none
that Unicode 18.0 does not have, which are the general categories `Cc`, `Cs`, `Zl`, `Zp`, `Co` and `Cn`.

**T** is the title in the form that goes into the keys: `NFKC_Casefold` of Unicode 18.0, then one space for every run of
U+0020 and none at the ends. `Friends`, ` friends ` and `FRIENDS` have the same T. A title whose T is empty is not valid.

Characters do not change their `NFKC_Casefold` from one version of Unicode to the next. So a program with older tables refuses
some titles that are valid, but it never works out another key. For a check of the tables, `groups.json` has the SHA-256 of all
the T of `x` + c + `x`, each followed by a line feed, for every character c that a title may hold, in ascending order.

## Keys

All keys are made in the same way, from a secret and some data. For c = 0, 1, 2, ... (4 bytes):

    HMAC-SHA512(key = secret, data = data || c)

The first 32 bytes are the private signing key and the last 32 the private encryption key. Take the first c for which both are
valid (not 0 and below the order of the curve) and the address of version 4 has a hash that starts with a zero byte. The hash is
Bitmessage's: RIPEMD-160(SHA-512(public signing key || public encryption key)), each with 65 bytes. About 256 tries are needed.

| Of | Secret | Data |
|---|---|---|
| the coordinator | the owner's private signing key \|\| private encryption key | `"ynotbit group coordinator v1"` \|\| T |
| the chan of a private group | the coordinator's private signing key \|\| private encryption key | `"ynotbit group chan v1"` \|\| created (8 bytes) \|\| number (8 bytes) \|\| L |
| the chan of a public group | the coordinator's address as text | `"ynotbit group open chan v1"` \|\| created (8 bytes) \|\| number (8 bytes) |

L is the SHA-256 of the addresses of all members at the moment of the change, the owner's among them, sorted as text, each
followed by a line feed.

The members of a private group get the chan's private encryption key and its public signing key. The private signing key stays
with the coordinator. The chan of a public group can be worked out by anybody, and no state names it.

## The owner's signature

A group says who owns it with a record that only the owner can make:

    {"address":"BM-...","signing":"...","encryption":"...","signature":"..."}

`signing` and `encryption` are the owner's public keys, and they must make the address. `signature` is ECDSA over SHA-256 of

    "ynotbit group owner v1" || coordinator's address as text || created (8 bytes) || owner's address as text

in 64 bytes, r and then s. ynotbit writes the lower s and takes the nonce of RFC 6979, so the record is always the same. A
reader accepts either s. Believe no state whose record is not valid.

## The state

A broadcast of the coordinator with an empty subject. It lives exactly 28 days, because its expiry says when it was made (see P
in [The list](#the-list)). Its body is:

| Member | What it is |
|---|---|
| `app`, `type`, `version` | `"ynotbit"`, `"group-state"`, 1 |
| `created` | when the group was made; never changes |
| `rev` | 1 for the first state, higher for every later one |
| `number` | the number of the chan |
| `kind` | `"private"` or `"public"` |
| `closed` | `true` when nobody can write any more |
| `requests` | `true` when strangers may ask to get in |
| `name` | the group's nickname, `"+friends"`; left out when it has none |
| `title`, `about` | the title, and a text about the group. A private group without a name has them in the box instead |
| `restored` | optional: `{"rev":18,"sha256":"...","next":1018}`, see [Which state is newer](#which-state-is-newer) |
| `owner`, `admins`, `members`, `limits`, `applied`, `held` | public groups only; a private one has them in the box |
| `wraps` | the content key, wrapped for everybody who may open the box |
| `box` | JSON, sealed with the content key |

The box of a **private** group:

| Member | What it is |
|---|---|
| `chan` | `{"key":"...","signing":"..."}`: the chan's private encryption key and its public signing key |
| `owner` | the owner's record |
| `admins` | a list of addresses, without the owner |
| `members` | 57 bytes for each: address (21), public encryption key (33; all of them 0 while the coordinator does not have it), day of joining (2), place in `by` (1) |
| `banned` | 22 bytes for each: address (21), place in `by` (1) |
| `by` | a list of addresses, the owner first: who let members in and who banned |
| `history` | `true` when newcomers may read what was written before |
| `limits` | see [Limits](#limits) |
| `applied`, `held` | tags, 8 bytes for each |
| `title`, `about` | when the group has no name |
| `server` | 8 bytes, only when the coordinator runs on a server |

The box of a **public** group has `letIn` (for each member, in the order of `members`, one byte: the place in `by`), `banned`,
`by` and, if need be, `server`. Its `members` stand in the clear with 23 bytes for each: address (21) and day of joining (2).

`members` and `banned` are in the order of the hashes, and of the versions where two hashes are the same. Nobody stands in a
list twice, nobody banned is a member, and the owner and all admins are members. `by` holds the owner, then the others in the
order in which `members` and then `banned` name them. At most 256 stand there; whoever finds no place counts as the owner. A
reader wants the owner in front, nobody twice, no more than 256 and no place without a name. It minds neither the order of the
others nor a name that nothing points to, and it takes the admins in any order.

What a writer keeps to: 200 members in a private group and 1000 in a public one, 10 admins, 500 banned, 2000 tags in `applied`,
100 in `held` for each admin, 500 code points in `about`, and 190,000 bytes for the whole body. A reader takes what is there.

### The wraps and the box

The box can be opened by the members of a private group, by the owner and the admins of a public one, and by the coordinator in
both. The content key is 32 random bytes, new for every state.

- `associated` = `<coordinator's address>:<created>:<rev>:<number>` as text, the numbers in decimal.
- `box` = a random nonce of 24 bytes || XChaCha20-Poly1305(content key, nonce, `associated`, the JSON).
- `wraps` = E || one entry of 48 bytes for each reader. E is the public key of a new random private key e.
- The entry of a reader with the public encryption key P is XChaCha20-Poly1305(k, a nonce of 24 zero bytes, `associated`, content
  key), where k is the first 32 bytes of SHA-512(`"ynotbit group wrap v1"` || E || P || x), and x the x coordinate (32 bytes) of
  the point e times P.
- The entries stand in the order of their bytes, which says nothing about whose they are. A reader works out k once and tries
  every entry.

The state of a public group names no keys, so the coordinator may not have the public key of one of its admins, or of a member
when the group becomes private. They have no entry then, and get one with a later state.

The coordinator says a state again every 14 days with byte for byte the same body.

### Limits

    {"chat":{"hour":120,"day":1000,"first":100,"bytes":4096},
     "post":{"hour":5,"day":20,"first":3,"bytes":261000},
     "admin":{"add":50,"removePercent":10,"removeMin":20},"keyChanges":6}

These are the numbers of a new group. A state always carries all of them. Each is 0 or more, and one that is higher than the
highest allowed counts as that:

| | `hour` | `day` | `first` | `bytes` |
|---|---|---|---|---|
| `chat` | 1200 | 10000 | 1000 | 16384 |
| `post` | 50 | 200 | 30 | 261000 |

`add` 500, `removePercent` 100, `removeMin` 200, `keyChanges` 60.

`chat` and `post` are the limits for one person, see [What a program takes from the chan](#what-a-program-takes-from-the-chan), and
`admin` those for one admin, see [What becomes of a statement](#what-becomes-of-a-statement). `keyChanges` is how often a day the
coordinator gives a private group a new number by itself. With 0 it does so only when it would say the state again anyway.

### Which state is newer

The one with the higher `created`. If that is the same, the one with the higher `rev`. If both are the same, the one whose body
has the lower SHA-256.

`restored` is there once the owner's program has gone on from a state that was no longer on the network. It names the newest
earlier state that it had, by `rev` and by the SHA-256 of the body, and `next`, the first `rev` after the gap. All later states
carry it too. A program that has a state with the same `created` which is newer than the one named there, and which does not have
the same `next`, knows that the group has gone on without it.

## Messages

A message between people, and one in the chan, is a Bitmessage message with an empty subject and this body:

    {"app":"ynotbit","type":"group","version":1,"cmd":"...","group":"BM-...", ...}

`group` is the coordinator's address. Ignore a message with another subject, and one that names another group than the one it came
to.

| `cmd` | From, to | Members | Lives |
|---|---|---|---|
| `chat` | a member into the chan | `sent`, `format`, `body` | 7 days |
| `post` | a member into the chan | `sent`, `format`, `subject`, `body` | 28 days |
| `add` | the owner or an admin into the chan | `id`, `time`, `address`, `signing`, `encryption` | 28 days |
| `remove`, `ban`, `unban` | the owner or an admin into the chan | `id`, `time`, `address` | 28 days |
| `leave` | a member into the chan (private) or to the coordinator (public) | `id`, `time` | 28 days |
| `hide`, `unhide` | the owner or an admin into the chan | `id`, `time`, `messages` | 28 days |
| `asks` | the owner or the coordinator into the chan (private) | `address`, `signing`, `encryption`, `words`, `until` | 7 days |
| `request` | anybody to the coordinator (private) or into the chan (public) | `words` | 7 days |
| `accept` | whoever was invited to the one who invited them | `token` | 4 days |
| `key` | the one who invited to whoever has accepted (private) | `state`, `key` | 4 days |
| `owner` | the coordinator to the owner | `title` | 28 days |
| `state` | a member to the coordinator | `object` | 4 days |
| `order` | the owner to the coordinator | `id`, `time`, and at least one of those below | 28 days |

- `format` is `"markdown"`. `body` of a chat is not blank. `subject` has no line break (U+000A, U+000D), and it and the `body`
  of a post are not both blank.
- `id` is 8 random bytes. `time` is when the statement was made. Both stay when it is sent again.
- `signing` and `encryption` are the public keys of `address`, and they must make it.
- `messages` are the ids of messages, 32 bytes each: one in a `hide`, 1 to 100 in an `unhide`. The id of a message is the SHA-256
  of the bytes that its sender signed. Of several about one message the later one counts (see [The list](#the-list)), and of two
  with the same time and tag the `unhide`. A `hide` of an admin does nothing to what the owner wrote. What it has folded stays
  folded when its author is no admin any more.
- `title` is a valid title, and `name` a nickname that begins with `+` ([docs/nickbot.md](nickbot.md)).
- `words` are 1 to 500 code points and not blank. `until` is when the request runs out.
- `token` is the 16 random bytes of the invite.
- `state` is the SHA-256 of the body of the state that `key` opens, and `key` its content key. Believe it only from the owner or
  from an admin of that state.
- `object` is a state as the network had it, the whole broadcast object.

An `order` goes from the owner to a coordinator that runs on a server. It has at least one of these: `admins` (all of them, a list
of addresses), `name` (`""` for none), `about`, `requests`, `history`, `limits`, `kind`, `allow` and `refuse` (tags of statements
that wait, one or more), `undo` (`{"admin":"BM-...","since":...,"except":["BM-...", ...]}`), `takeOver` (the SHA-256 of the body
of a state to go on from), `changeKey` and `close` (both only ever `true`). The lists of addresses may be empty.

An **invite** is a letter from a person to a person. After its words it has the last line of [the bot trailer](bot-trailer.md):

    group: {"v":1,"cmd":"invite","group":"BM-...","title":"Friends","name":"+friends","kind":"private","token":"..."}

`name` is left out when the group has none. An invite that its reader cannot take stays the letter that it is, above all one to a
group in which they are on the list, and one whose `token` was there before in a letter with other words: people quote an invite
below words of their own.

With a **group-recover** broadcast, which has an empty subject like a state and lives 28 days, the coordinator asks the members
for a newer state than the one it names, or for any (0 and 0):

    {"app":"ynotbit","type":"group-recover","version":1,"created":1797552000,"rev":17}

## The list

The newest state has a list: the members, the admins and the banned. Statements change it at once for every program that has
them, and the coordinator puts them into the next state. All programs that have got the same statements and the same states, with
every copy of a state that was said again, have the same list, in whatever order these came, if they can open the box. The others
do not know who is banned, so until the next state their list may differ from that of the rest. Only what goes over an admin's
limits depends on the day a statement arrived.

**P**, the time of a state, is its signed expiry less 28 days. If it was said again, the latest one counts.

A statement asks for `add`, `remove`, `ban`, `unban` or `leave`. It has an author (who signed the message), an id, a time, the
moment it arrived, and a person it is about, who for a `leave` is the author. It arrived when the program's node got it, not when
the program opened it. **The later of two statements is the one with the higher `time`, and at the same `time` the one with the
higher tag.** Where a time in milliseconds meets one in seconds, the milliseconds are cut off.

A statement that comes again with the same author, id, time and content is still one statement, which arrived when the first copy
did. Two that say different things are two statements, also when they have the same id. When both the time and the tag of two are
the same, these decide in turn which is the later one: the command, by its place in the list above, the address of the person, and
the address of the author. Tags and addresses are compared byte by byte.

A list **shows** what a statement asks for:

| | when |
|---|---|
| `add` | the person is a member |
| `remove`, `leave` | the person is no member |
| `ban` | the person is no member and is banned |
| `unban` | the person is not banned |

A program that cannot open the box does not know who is banned. For it a `ban` shows when the person is no member, and an `unban`
always.

A list **allows** a statement unless

- it is about the owner, or
- an admin asks to `remove` or `ban` an admin, or
- an admin asks to `unban` somebody whom the owner banned.

### What becomes of a statement

The first line that fits:

1. **Ignored**: the author is neither the owner nor an admin. For a `leave`: the author is no member, and no `add` of the owner or
   an admin is about them.
2. **Ignored**: its time is more than 28 days before P.
3. **Done**: its tag is in `applied`.
4. **Refused**: the state's list does not allow it, or the owner has refused it.
5. **Done**: its time is not after P, and the state's list shows what it asks for.
6. **Waits**: it is an admin's `add`, `remove` or `ban`, and it goes over the limits (below) or its tag is in `held`; unless the
   owner has allowed it.
7. **Counts**.

*The owner has refused it* and *has allowed it* are the answers to what waits. Only the coordinator's program knows them, until
the next state. An answer names a tag. *Allowed* is only what had arrived by the second in which the owner said so: an admin can
use one id for many people, and what comes with it later needs an answer of its own.

**Limits of an admin.** They hold for each admin and each day on which statements arrived. An admin may let in `limits.admin.add`
people, and may put out (`remove` and `ban` together) the higher of `removeMin` and `removePercent` % of the number of members in
the state, rounded down. Put the statements of one admin, one day and one of the two kinds in this order:

1. what the state has *taken in*: the done ones (lines 3 and 5), and of the old and the refused ones (lines 2 and 4) those that ask
   for what the state's list shows;
2. the other old ones, and those that would count.

Within both, the one that arrived first goes first, and among those that arrived together the earlier one. What else is refused has
no place, nor has what waits because its tag is in `held`. Number the people they are about, each only once. A statement about
somebody beyond the limit waits, if it would count.

The old ones have a place because a state may have taken them in a minute ago. Without that, an admin who gives their words a time
of 28 days before P would have the whole limit again with every state. So a program remembers a statement at least until the day on
which it arrived is over, however old it says that it is. What was taken in goes first because the others may have waited until
they were too old: they arrived earlier, and with their places one more could go out (or come in) for each of them.

**An admin whom the owner is putting out** has no more say. If the owner's last `add`, `remove` or `ban` about an admin that is
done or counts is a `remove` or a `ban` that counts, then all of that admin's statements that would count or wait are ignored,
except a `leave`. For everything else they are still an admin.

### The new list

Look at every person that a statement is about, and only at statements that are done or count.

**In or out.** Of the `add`, `remove`, `ban` and `leave` about a person, take the last one of each author.

- The person is out if one of these is a `remove` or a `ban` that counts, or a `leave` that counts and is later than every `add`
  among them, done or not. Whoever is out is no admin either.
- Otherwise the person is in if one of these is an `add` that counts and is later than every `remove`, `ban` and `leave` about the
  person that is done.
- Otherwise nothing changes.

An `add` that counts but is not later than a `remove`, `ban` or `leave` that is done has no say, neither in the first point nor in
what follows.

**Bans.** Of the `ban` and `unban` about a person, take the last one of each author.

- The person is banned, and out, if one of these is a `ban` that counts. If the owner is the author of one that counts, it is the
  owner's ban. Otherwise a ban that was there keeps its author, and a new one is that of the author of the earliest that counts.
- Otherwise the ban is lifted if one of these is an `unban` that counts and is later than every `ban` about the person that is
  done.

**Room.** Those who are out go first, and so do the bans that are lifted. The others take their places in order of time: the time
of a person is that of the earliest among their `ban`s or `add`s above, so of those that count, are the last of their author and
have a say. New bans are entered while there are fewer than 500; after that a `ban` only puts out. Then those who are in and were
not become members, as long as they are not banned and there are fewer than 200 members (private) or 1000 (public). Their day of
joining is the day of the `time` of that earliest `add`, and its author is the one who let them in. Who was a member already keeps
both.

## The next state

The coordinator's program works out the new list with all the statements it has. The owner may then change it: appoint or dismiss
an admin, undo what an admin did, change the kind. The next state has this list. Another kind takes nobody off it, also nobody
whose public key the coordinator does not have. Let *now* be the time P of the next state.

Statements go into its `applied` and `held` like this. Leave out those from more than 28 days before *now*, a `leave` that was
ignored and whose author is no member of the new list, and all whose author is neither the owner nor an admin **of the new list**
(a `leave` stays). For each of the others:

1. If its time is not after *now* and the new list shows what it asks for, it is not listed.
2. If it waits and the new list allows it, it goes into `held`, at most 100 for each author. Those that arrived first go in, and
   among those that arrived together the earlier ones.
3. All others go into `applied`.

The owner's orders of the last 28 days always go into `applied`. Both lists have the earlier ones first. In front of them stay the
tags of the old state that belong to no statement or order the program has, until it has seen them there for 28 days. If `applied`
has more than 2000 then, the first ones give way. No tag stands in a list twice.

So nothing that the coordinator knew changes the new state, however late it reaches somebody, as long as there was room for it in
`applied`. When the owner makes somebody an admin, the program has to know what this person said in the chan before, or it will
count.

An admin who says thousands of things can fill `applied`. Then older statements count again, and the list may change or the
number go up from one state to the next without end. So the owner's program says when `applied` is full: with that admin
dismissed, all they said is left out.

**The chan's number goes up** when the kind changes, and in a private group also when a member is missing, when somebody is new
and `history` is `false`, when somebody was let in and is out again before any state had them, and when the owner asks for it.
Otherwise it stays. The third of these is an `add` that counts, or that the owner has refused, about somebody who is neither a
member of the old state nor of the new list: whoever let them in may have given them the key.

**A new state is due** when the number goes up, when the members, the admins, the banned or the kind differ, when `applied` or
`held` gets a tag that is not there in the current state, or when the coordinator has got the public key of a member who stands in
the state of a private group without one, and of course when the owner has changed something else. If none is due, the current one
can be said again.

**A silent group.** A group that is open and whose newest state has a P of 28 days ago or more, or that has no state yet after a
restore, is silent. While it is silent the coordinator publishes no state, puts nothing into the chan, lets nobody in and asks
nobody for a key; what is waiting stays until a state that is newer than 28 days arrives. Instead it asks the members for a newer
state with a `group-recover` broadcast. If none arrives that ends the silence, the owner's program goes on from the newest state
it has with `rev` raised by 1000 and `restored` naming that state, either by itself a day after the first question went out (when
the mailbox has seen a live state of the group) or on the owner's word (`takeOver`). A state that a member sends back after the
group has gone on without it is kept aside for the owner to take over or leave, and named in `restored` so other members do not
keep sending it.

## What a program takes from the chan

For every object that opens with the key of one of the group's chans, take the first line that fits. The list is the newest state
with the statements that count. When a message that was taken or folded comes once more as another object, which its id tells, it
is dropped ahead of all this: anybody can send a signed message again.

What was dropped is judged again when its sender becomes a member or an admin, because the news of that may come after the first
thing they say. Whenever a state comes, also an older one or one that is said again, all statements are judged again, also those
that were taken: it may tell that the group is closed or in another chan, or since when. So for the statements it does not matter
in which order things come.

**The moment** a message counts for is its `sent` or `time`, but never before its expiry less its life, and never after its
arrival, which has the last word. Its life is the one in the table of [the messages](#messages).

1. The sender is the chan that the object came from: dropped. Nobody writes anonymously.
2. The group is in another chan now, and the object expires later than its life and 7 days after the group left this one: dropped.
   It left at the P of the first state that is newer than every state with this chan.
3. The group is closed, and the message is an `asks` or a `request`, or its moment is after the closing: dropped. It was closed at
   the P of the first state that is newer than every state in which it was open.
4. `asks`: taken in a private group from the owner or the coordinator. Otherwise dropped.
5. `request`: taken in a public group by the programs of the owner and the admins, if `requests` is `true`, the sender is no
   member and not known to be banned, and the object expires at most 7 days and 3 hours after its arrival. Otherwise dropped.
6. A statement, a `hide` or an `unhide`: dropped if its `time` is more than 3 hours after its expiry less 28 days. A `leave` is
   taken from a member or a former one, also when the group is public now. `hide` and `unhide` are taken from the owner and from an
   admin on the list. `add`, `remove`, `ban` and `unban` are taken from the owner and from every admin of the newest state, also
   from one who has left or was put out since: the rules above say what becomes of them. Otherwise dropped.
7. A `chat` or a `post` of somebody who is no member: folded if they were one and its moment is before the one when they went out.
   Otherwise dropped.
8. A `chat` or a `post` of a member: folded if it goes over a limit, otherwise taken.
9. Everything else is dropped.

When a state is said again, its P moves, and a program may have missed the first state that fits. So for lines 2 and 3 the
earliest P counts that the program has seen of any state that fits. Somebody went out at the `time` of the statement that put
them out, or at the P of a state without them: the earliest of these that the program knows since they were last a member.

The coordinator treats a `leave` that was sent to it as line 6 says. A `request` that was sent to it is taken as line 5 says, but
when the group is private: who asks to get into a public group does so in its chan.

Whoever was a member once can send one `leave` after another, and in a public group nobody can keep them from it. Only the last
one matters for the list. So of the `leave`s of one person a program keeps the 100 latest.

*Folded* means: not stored, not announced and not counted as unread. The program shows one line for each person and day (that
of the moment).

**Limits for one person.** They hold for everybody. `chat` and `post` are counted apart, all chans of the group together, and only
what was taken counts.

- `hour`, `day`: how many in one hour of the clock and on one day (UTC), by the messages' moments.
- `first`: in place of `day`, if it is lower, for every moment up to the end of the 6th day after the day of joining, also for one
  before that day. It does not hold for the owner and the admins.
- `bytes`: the size of the `body` in UTF-8, for a post of `subject` and `body` together.

A program does not send what the others would fold. It cannot know their clocks: a reader whose clock is some minutes slow takes
the first messages of an hour or a day for the one before, and folds them if that was full. So in the first ten minutes of an hour
or a day the writer's program counts what it sends for the one before too.

## Coordinator on a server

When the owner moves a group's coordinator to a headless server (`group_coordinator`), the app saves an unencrypted JSON file
(`bmc/group_server.h`) and publishes a new state carrying the file's 8-byte `server` identifier inside `box`:

    {"app":"ynotbit","type":"group-coordinator","version":1,"group":"BM-...","title":"Friends",
     "server":"<base64 8 bytes>","signing":"<base64 32 bytes>","encryption":"<base64 32 bytes>",
     "state":"<base64 latest broadcast object>"}

- The file holds only the coordinator's signing and encryption private keys — never the owner's keys.
- The server program opens states with the coordinator's keys alone and stays idle until a state's `server` field matches its
  8-byte identifier.
- While that server runs the group, the owner's app publishes no states and sends owner-only changes as `order` messages to the
  coordinator's address (repeated every 14 days until `applied` carries their tag). The server accepts `order` messages from the
  group's owner alone.
- Selecting *Run it here* publishes a state without `server`; saving a new file publishes a state with a fresh 8-byte `server`
  identifier. Either stops the previous server permanently, including when it was offline and starts later.
- The coordinator's keys stay out of the vault so the server answers neither `getpubkey` nor acknowledgments.

## Test vectors

`tests/golden/groups.json` has titles, keys, the owner's records, seals, whole states and messages, good ones and bad ones.
`tests/golden/group-rules.json` has cases for the list, for the next state and for what is taken from a chan. Both begin with a
line that says how to read them. `tests/group_vectors.py` makes them. It is an implementation of this document on its own, in
Python without any library, and shares nothing with ynotbit's code.
