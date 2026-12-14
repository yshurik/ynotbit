# Chan posts that every client reads: design

Date: 2026-12-14. Approved in chat ("chan fix") from the short design given there; the points
marked *call* are mine, made where the conversation left a choice.

## Why

Users in the #bitmessage chan report that some chan posts sent with ynotbit never reach
PyBitmessage, while a second ynotbit gets them all. The cause is verified in both codebases:

- The Channels page opens the composer with the chan as both From and To. There the switch reads
  "Personal" | "Anonymous". "Anonymous" saves draft kind `broadcast`, and Delivery::plan sends a
  broadcast (type 3) signed by the chan (`bmclient/src/delivery.cpp`).
- PyBitmessage decrypts only the broadcasts of its subscriptions (`processbroadcast`, "We're not
  interested in this broadcast."), joining a chan subscribes to nothing, and its broadcast tab
  offers no chan as sender. Every "Anonymous" post is lost there, by PyBitmessage's design.
- "Personal" with the chan as From sends a msg signed by the chan: anonymous, so the label
  promises what the post does not do.

## Goal

A chan post from ynotbit is what PyBitmessage sends and reads: a msg (type 2) to the chan's
address, signed by the chan (anonymous) or by one of the user's own identities (personal).

Non-goals: how posts are received (chan broadcasts from older ynotbit versions still show);
letters already queued (they go out as they were queued).

Anti-goal: the user's address shown in a chan without the user choosing it.

## Approaches

1. **Chosen.** The recipient decides the switch: when To is one of the vault's chans, the switch is
   Personal | Anonymous and picks who signs; nothing is broadcast. It is PyBitmessage's own model,
   one object per post.
2. Send a broadcast and a msg: twice the proof of work, and a duplicate in every ynotbit.
3. Ask PyBitmessage users to subscribe to their chans: ynotbit cannot change other clients, and
   PyBitmessage still could not answer in kind.

## Design

- **Chan post**: To is one of the vault's chans. The switch reads Personal | Anonymous; both save
  draft kind `direct`. To stays visible in both.
  - Anonymous: From is the chan, and cannot be changed.
  - Personal: From is one of the user's own identities: the last one chosen in this composer,
    else the default identity, else the first. Chans cannot be chosen. With no identity of the
    user's own, Personal is off and its tooltip says why.
  - *Call:* the composer opens in the mode its From implies. The Channels page and a reply in a
    chan open with the chan as From, so Anonymous: the object older versions sent by default (a
    msg signed by the chan), and no address shown unasked.
- **Mail**: To is anything else. Private mail | Public mail as before. Public mail never goes from
  a chan: chans cannot be chosen then, and a chan in From moves to the default identity. A private
  letter from a chan stays possible, as in PyBitmessage.
- *Call:* typing a chan's address into To makes it a chan post, its mode from From (the chan:
  Anonymous; an own identity: Personal; another chan: Anonymous, from this chan). Typing it away
  makes it private mail, so To does not vanish while it is typed in.
- *Call:* a draft that an older version saved as a chan broadcast reopens as an Anonymous chan post
  and is saved again as a letter, so Send works.
- Hints. Personal: "Signed with your own address: anyone who knows the channel phrase can read it
  and see who wrote it." Anonymous: "Signed with the channel's shared address: anyone who knows the
  channel phrase can read it, and nobody can tell who wrote it." Personal off: "Make an identity of
  your own to sign posts with it."
- **Core**: Client::sendLetter refuses a broadcast from a chan, "A chan cannot send public mail"
  (error catalogue and the six translations), whatever asks for it.
- **API**: `POST /v1/posts` with a chan as `from` is 400 `refused` before anything is saved.
  docs/local-api.md says so, and how to post in a chan (a letter to it, from it or from you).
- **READMEs** (all seven): the Channels bullet says how a chan post goes out; the Feed's post box
  sentence no longer says that chan posts stay in the composer.

## Left to the builder

Widget mechanics: disabling items of the From list, guarding the switch against its own signals.
