#!/usr/bin/env python3
"""The format and the rules of groups (docs/groups.md) in Python, written apart from the app's C++.

It makes the test vectors that the app's core is tested against, and any other program can be:

    tests/golden/groups.json        titles, keys, seals, states and messages
    tests/golden/group-rules.json   what statements do to a list, and what an app takes from a chan

    python3 tests/group_vectors.py                  writes both files again
    python3 tests/group_vectors.py --check          fails if they are not what it would write
    python3 tests/group_vectors.py --unicode DIR    works out UNICODE_DIGEST (below) from the files
                                                    of the Unicode Character Database in DIR

It needs Python 3.9 or later and nothing else. The keys in here are made from words that everybody
can read, so they are for tests only.
"""
import base64
import hashlib
import hmac
import json
import pathlib
import sys
import unicodedata

ROOT = pathlib.Path(__file__).resolve().parent.parent
FORMAT = ROOT / "tests" / "golden" / "groups.json"
RULES = ROOT / "tests" / "golden" / "group-rules.json"

HOUR = 3600
DAY = 24 * HOUR
WEEK = 7 * DAY
LIFE = 28 * DAY  # of everything but a chat, a request and what passes one on
GRACE = 3 * HOUR  # for clocks that are wrong


def sha256(data):
    return hashlib.sha256(data).digest()


def sha512(data):
    return hashlib.sha512(data).digest()


def be(value, size):
    return value.to_bytes(size, "big")


def b64(data):
    return base64.b64encode(data).decode()


def unb64(text):
    return base64.b64decode(text, validate=True)


class Dice:
    """Numbers that look random and are the same on every computer."""

    def __init__(self, words):
        self.seed, self.count, self.rest = sha256(words), 0, b""

    def bytes(self, size):
        while len(self.rest) < size:
            self.rest += sha256(self.seed + be(self.count, 8))
            self.count += 1
        out, self.rest = self.rest[:size], self.rest[size:]
        return out

    def below(self, limit):
        return int.from_bytes(self.bytes(8), "big") % limit

    def pick(self, items):
        return items[self.below(len(items))]

    def chance(self, percent):
        return self.below(100) < percent


# ---- secp256k1 ---------------------------------------------------------------------------------

P = 2**256 - 2**32 - 977
N = 0xFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFFEBAAEDCE6AF48A03BBFD25E8CD0364141
G = (0x79BE667EF9DCBBAC55A06295CE870B07029BFCDB2DCE28D959F2815B16F81798,
     0x483ADA7726A3C4655DA4FBFC0E1108A8FD17B448A68554199C47D08FFB10D4B8)


def add_points(a, b):
    """The sum of two points; None is the point at infinity."""
    if a is None:
        return b
    if b is None:
        return a
    if a[0] == b[0]:
        if (a[1] + b[1]) % P == 0:
            return None
        slope = 3 * a[0] * a[0] * pow(2 * a[1], -1, P) % P
    else:
        slope = (b[1] - a[1]) * pow(b[0] - a[0], -1, P) % P
    x = (slope * slope - a[0] - b[0]) % P
    return x, (slope * (a[0] - x) - a[1]) % P


def multiples_of_g():
    """G times 0 to 15 for each half byte of a number, so that a public key is 64 additions."""
    table, base = [], G
    for _ in range(64):
        row = [None]
        for _ in range(15):
            row.append(add_points(row[-1], base))
        table.append(row)
        base = add_points(row[-1], base)
    return table


MULTIPLES = multiples_of_g()


def double(x, y, z):
    s, m = 4 * x * y * y % P, 3 * x * x % P
    x2 = (m * m - 2 * s) % P
    return x2, (m * (s - x2) - 8 * y * y * y * y) % P, 2 * y * z % P


def times(k, point=None):
    """k times a point, or times G. In Jacobian coordinates, which take one division at the end."""
    x, y, z = 0, 1, 0
    if point is None:
        parts = [MULTIPLES[i][k >> 4 * i & 15] for i in range(64)]
    else:
        parts = [point if bit == "1" else None for bit in bin(k)[2:]]
    for part in parts:
        if point is not None and z:
            x, y, z = double(x, y, z)
        if part is None:
            continue
        if not z:
            x, y, z = part[0], part[1], 1
            continue
        zz = z * z % P
        u, v = part[0] * zz % P, part[1] * zz * z % P
        h, r = (u - x) % P, (v - y) % P
        if h == 0:
            assert r == 0, "a point and its opposite: not met with these keys"
            x, y, z = double(x, y, z)
            continue
        hh = h * h % P
        hhh, w = hh * h % P, x * hh % P
        x2 = (r * r - hhh - 2 * w) % P
        x, y, z = x2, (r * (w - x2) - y * hhh) % P, z * h % P
    inverse = pow(z, -1, P)
    square = inverse * inverse % P
    return x * square % P, y * square * inverse % P


def valid_secret(secret):
    return 0 < int.from_bytes(secret, "big") < N


def public(secret):
    return times(int.from_bytes(secret, "big"))


def compressed(point):
    return bytes([2 + (point[1] & 1)]) + be(point[0], 32)


def uncompressed(point):
    return b"\4" + be(point[0], 32) + be(point[1], 32)


def expand(key):
    """The point of a compressed public key."""
    x = int.from_bytes(key[1:], "big")
    y = pow(x * x * x + 7, (P + 1) // 4, P)
    if len(key) != 33 or key[0] not in (2, 3) or x >= P or y * y % P != (x * x * x + 7) % P:
        raise ValueError("no public key")
    return x, y if y & 1 == key[0] & 1 else P - y


def shared_x(secret, point):
    return be(times(int.from_bytes(secret, "big"), point)[0], 32)


def sign(secret, data):
    """ECDSA over SHA-256 with the nonce of RFC 6979 and the lower s: r and s, 32 bytes each."""
    digest = sha256(data)
    e, d = int.from_bytes(digest, "big"), int.from_bytes(secret, "big")
    v, k = b"\1" * 32, b"\0" * 32
    for mark in (b"\0", b"\1"):
        k = hmac.digest(k, v + mark + secret + be(e % N, 32), "sha256")
        v = hmac.digest(k, v, "sha256")
    while True:
        v = hmac.digest(k, v, "sha256")
        nonce = int.from_bytes(v, "big")
        if 0 < nonce < N:
            r = times(nonce)[0] % N
            s = pow(nonce, -1, N) * (e + r * d) % N
            if r and s:
                return be(r, 32) + be(min(s, N - s), 32)
        k = hmac.digest(k, v + b"\0", "sha256")
        v = hmac.digest(k, v, "sha256")


def signed(key, data, signature):
    """Whether a signature is that of a public key. Either of the two values of s is one."""
    if len(signature) != 64:
        return False
    r, s = int.from_bytes(signature[:32], "big"), int.from_bytes(signature[32:], "big")
    if not (0 < r < N and 0 < s < N):
        return False
    e, inverse = int.from_bytes(sha256(data), "big"), pow(s, -1, N)
    point = add_points(times(e * inverse % N), times(r * inverse % N, expand(key)))
    return point is not None and point[0] % N == r


# ---- Addresses ---------------------------------------------------------------------------------

DIGITS = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz"


def address_hash(signing, encryption):
    """The 20 bytes of an address, from its two public points."""
    keys = uncompressed(signing) + uncompressed(encryption)
    return hashlib.new("ripemd160", sha512(keys)).digest()


def address_text(version, ripe):
    zeros = len(ripe) - len(ripe.lstrip(b"\0"))
    data = bytes([version, 1]) + ripe[zeros if version == 4 else min(zeros, 2):]
    number, text = int.from_bytes(data + sha512(sha512(data))[:4], "big"), ""
    while number:
        number, digit = divmod(number, 58)
        text = DIGITS[digit] + text
    return "BM-" + text


def address_bytes(text):
    """Version and hash: the 21 bytes that stand for an address in the lists of a state."""
    number = 0
    for c in text[3:]:
        number = number * 58 + DIGITS.index(c)
    data = number.to_bytes((number.bit_length() + 7) // 8, "big")
    if text[:3] != "BM-" or sha512(sha512(data[:-4]))[:4] != data[-4:] or data[1] != 1:
        raise ValueError("no address")
    return data[:1] + data[2:-4].rjust(20, b"\0")


def by_hash(address):
    """The order of the lists: by the hash, then by the version."""
    data = address_bytes(address)
    return data[1:] + data[:1]


class Person:
    """An address with its keys, made from words."""

    def __init__(self, words, version=4):
        self.take(sha256(b"sign " + words), sha256(b"encrypt " + words), version)

    def take(self, signing, encryption, version=4):
        self.signing, self.encryption = signing, encryption
        s, e = public(signing), public(encryption)
        self.signing_key, self.encryption_key = compressed(s), compressed(e)
        self.address = address_text(version, address_hash(s, e))
        return self


# ---- XChaCha20-Poly1305 ------------------------------------------------------------------------


def words32(data):
    return [int.from_bytes(data[i:i + 4], "little") for i in range(0, len(data), 4)]


def chacha_rounds(state):
    x = list(state)
    mask = 0xFFFFFFFF
    for _ in range(10):
        for a, b, c, d in ((0, 4, 8, 12), (1, 5, 9, 13), (2, 6, 10, 14), (3, 7, 11, 15),
                           (0, 5, 10, 15), (1, 6, 11, 12), (2, 7, 8, 13), (3, 4, 9, 14)):
            for first, second in ((16, 12), (8, 7)):
                x[a] = x[a] + x[b] & mask
                v = x[d] ^ x[a]
                x[d] = (v << first | v >> 32 - first) & mask
                x[c] = x[c] + x[d] & mask
                v = x[b] ^ x[c]
                x[b] = (v << second | v >> 32 - second) & mask
    return x


CHACHA = words32(b"expand 32-byte k")


def chacha(key, counter, nonce, data):
    out = bytearray()
    for i in range(0, len(data), 64):
        state = CHACHA + words32(key) + [counter + i // 64] + words32(nonce)
        block = b"".join((a + b & 0xFFFFFFFF).to_bytes(4, "little")
                         for a, b in zip(chacha_rounds(state), state))
        out += bytes(a ^ b for a, b in zip(data[i:i + 64], block))
    return bytes(out)


def poly1305(key, data):
    r = int.from_bytes(key[:16], "little") & 0x0FFFFFFC0FFFFFFC0FFFFFFC0FFFFFFF
    total = 0
    for i in range(0, len(data), 16):
        total = (total + int.from_bytes(data[i:i + 16] + b"\1", "little")) * r % (2**130 - 5)
    return (total + int.from_bytes(key[16:], "little") & 2**128 - 1).to_bytes(16, "little")


def aead(key, nonce, associated, text, opening=False):
    """XChaCha20-Poly1305 as libsodium has it (crypto_aead_xchacha20poly1305_ietf)."""
    x = chacha_rounds(CHACHA + words32(key) + words32(nonce[:16]))
    subkey = b"".join(v.to_bytes(4, "little") for v in x[:4] + x[12:])
    short = b"\0" * 4 + nonce[16:]
    body = text[:-16] if opening else chacha(subkey, 1, short, text)

    def padded(data):
        return data + b"\0" * (-len(data) % 16)

    tag = poly1305(chacha(subkey, 0, short, b"\0" * 32),
                   padded(associated) + padded(body) + len(associated).to_bytes(8, "little")
                   + len(body).to_bytes(8, "little"))
    if not opening:
        return body + tag
    return chacha(subkey, 1, short, body) if tag == text[-16:] else None


# ---- Titles ------------------------------------------------------------------------------------

# What a title holds nothing of: control characters, line breaks, private characters, and those
# that this version of Unicode does not have.
REFUSED = ("Cc", "Cs", "Zl", "Zp", "Co", "Cn")

# Default_Ignorable_Code_Point, which NFKC_Casefold drops.
IGNORABLE = [(0xAD, 0xAD), (0x34F, 0x34F), (0x61C, 0x61C), (0x115F, 0x1160), (0x17B4, 0x17B5),
             (0x180B, 0x180F), (0x200B, 0x200F), (0x202A, 0x202E), (0x2060, 0x206F),
             (0x3164, 0x3164), (0xFE00, 0xFE0F), (0xFEFF, 0xFEFF), (0xFFA0, 0xFFA0),
             (0xFFF0, 0xFFF8), (0x1BCA0, 0x1BCA3), (0x1D173, 0x1D17A), (0xE0000, 0xE0FFF)]

# What unicode_digest() gives for the files of Unicode 18.0.0.
UNICODE_VERSION = "18.0.0"
UNICODE_DIGEST = "1cfafc24666a938c07d9108e7d01bf36b514b0f82615b36c6ae5dcea3476bba2"


def nfkc_casefold(text):
    before = None
    while text != before:
        before = text
        text = "".join(c for c in text if not any(a <= ord(c) <= b for a, b in IGNORABLE))
        text = unicodedata.normalize("NFKC", text.casefold())
    return text


def one_spaced(text):
    return " ".join(part for part in text.split(" ") if part)


def title_form(title):
    """T of the document, for titles whose characters this Python knows."""
    assert all(unicodedata.category(c) not in REFUSED for c in title)
    return one_spaced(nfkc_casefold(title))


# ---- Keys --------------------------------------------------------------------------------------


def derive(key, data):
    """The first two keys that make a version 4 address whose hash starts with a zero byte."""
    c = 0
    while True:
        half = hmac.digest(key, data + be(c, 4), "sha512")
        if valid_secret(half[:32]) and valid_secret(half[32:]):
            if address_hash(public(half[:32]), public(half[32:]))[0] == 0:
                return Person.__new__(Person).take(half[:32], half[32:]), c
        c += 1


def coordinator_of(owner, title):
    return derive(owner.signing + owner.encryption,
                  b"ynotbit group coordinator v1" + title_form(title).encode())


def list_hash(addresses):
    return sha256("".join(a + "\n" for a in sorted(addresses)).encode())


def private_chan(coordinator, created, number, addresses):
    return derive(coordinator.signing + coordinator.encryption,
                  b"ynotbit group chan v1" + be(created, 8) + be(number, 8) + list_hash(addresses))


def public_chan(coordinator, created, number):
    return derive(coordinator.encode(),
                  b"ynotbit group open chan v1" + be(created, 8) + be(number, 8))


def owner_bytes(owner, coordinator, created):
    return b"ynotbit group owner v1" + coordinator.encode() + be(created, 8) + owner.encode()


def owner_record(owner, coordinator, created, address=None):
    """The record that says who owns a group. With another's address it is a forgery: everything
    is right in it, except that the keys do not make the address."""
    address = address or owner.address
    return {"address": address, "signing": b64(owner.signing_key),
            "encryption": b64(owner.encryption_key),
            "signature": b64(sign(owner.signing, owner_bytes(address, coordinator, created)))}


def owner_valid(record, coordinator, created):
    signing, encryption = unb64(record["signing"]), unb64(record["encryption"])
    return address_bytes(record["address"])[1:] == \
        address_hash(expand(signing), expand(encryption)) and \
        signed(signing, owner_bytes(record["address"], coordinator, created),
               unb64(record["signature"]))


# ---- What a state is sealed with ---------------------------------------------------------------


def wrap_key(ephemeral, reader, x):
    return sha512(b"ynotbit group wrap v1" + ephemeral + reader + x)[:32]


def wrap(ephemeral, content_key, associated, readers):
    """The content key for each reader, who are given by their public encryption keys."""
    e = compressed(public(ephemeral))
    return e + b"".join(sorted(
        aead(wrap_key(e, reader, shared_x(ephemeral, expand(reader))), b"\0" * 24, associated,
             content_key) for reader in readers))


def unwrap(wraps, associated, secret):
    e = wraps[:33]
    key = wrap_key(e, compressed(public(secret)), shared_x(secret, expand(e)))
    for i in range(33, len(wraps), 48):
        content_key = aead(key, b"\0" * 24, associated, wraps[i:i + 48], opening=True)
        if content_key is not None:
            return content_key
    return None


def seal(content_key, nonce, associated, text):
    return nonce + aead(content_key, nonce, associated, text)


def unseal(content_key, associated, box):
    return aead(content_key, box[:24], associated, box[24:], opening=True)


# ---- States ------------------------------------------------------------------------------------

LIMITS = {"chat": {"hour": 120, "day": 1000, "first": 100, "bytes": 4096},
          "post": {"hour": 5, "day": 20, "first": 3, "bytes": 261000},
          "admin": {"add": 50, "removePercent": 10, "removeMin": 20}, "keyChanges": 6}


HIGHEST = {"chat": {"hour": 1200, "day": 10000, "first": 1000, "bytes": 16384},
           "post": {"hour": 50, "day": 200, "first": 30, "bytes": 261000},
           "admin": {"add": 500, "removePercent": 100, "removeMin": 200}, "keyChanges": 60}


def capped(limits, highest=HIGHEST):
    """The limits as they count: none is higher than the highest allowed."""
    return {k: capped(limits[k], most) if isinstance(most, dict) else min(limits[k], most)
            for k, most in highest.items()}


def compact(value):
    return json.dumps(value, ensure_ascii=False, separators=(",", ":"))


def tags64(tags):
    return b64(b"".join(bytes.fromhex(t) for t in tags))


def state_parts(state):
    """The clear part and the box of a state in plain words, which is how groups.json has it."""
    private = state["kind"] == "private"
    members = sorted(state["members"], key=lambda m: by_hash(m["address"]))
    banned = sorted(state["banned"], key=lambda b: by_hash(b["address"]))
    by = list(state.get("by", [state["owner"]["address"]]))
    for entry in members + banned:
        if entry["by"] not in by and len(by) < 256:
            by.append(entry["by"])

    def place(entry):
        return bytes([by.index(entry["by"]) if entry["by"] in by else 0])

    clear = {"app": "ynotbit", "type": "group-state", "version": 1, "created": state["created"],
             "rev": state["rev"], "number": state["number"], "kind": state["kind"],
             "closed": state["closed"], "requests": state["requests"]}
    if state["name"]:
        clear["name"] = state["name"]
    words = {"title": state["title"], "about": state["about"]}
    if not private or state["name"]:
        clear.update(words)
    if state.get("restored"):
        clear["restored"] = state["restored"]
    lists = {"limits": state["limits"], "applied": tags64(state["applied"]),
             "held": tags64(state["held"])}
    bans = {"banned": b64(b"".join(address_bytes(b["address"]) + place(b) for b in banned)),
            "by": by}
    if private:
        box = {"chan": state["chan"], "owner": state["owner"], "admins": state["admins"],
               "members": b64(b"".join(
                   address_bytes(m["address"]) + (unb64(m["encryption"]) or bytes(33)) +
                   be(m["day"], 2) + place(m) for m in members)),
               **bans, "history": state["history"], **lists}
        if not state["name"]:
            box.update(words)
    else:
        clear.update({"owner": state["owner"], "admins": state["admins"],
                      "members": b64(b"".join(address_bytes(m["address"]) + be(m["day"], 2)
                                              for m in members)), **lists})
        box = {"letIn": b64(b"".join(place(m) for m in members)), **bans}
    if state.get("server"):
        box["server"] = state["server"]
    return clear, box


def readers_of(state, coordinator):
    """The public encryption keys of all who may open the box, as far as they are known."""
    bosses = [state["owner"]["address"], *state["admins"]]
    return [unb64(m["encryption"]) for m in state["members"] if m["encryption"] and
            (state["kind"] == "private" or m["address"] in bosses)] + [coordinator.encryption_key]


def seal_state(clear, box, readers, coordinator, dice):
    """The body of a state, and the random numbers that went into it."""
    associated = associated_data(coordinator, clear)
    content_key, nonce, ephemeral = dice.bytes(32), dice.bytes(24), dice.bytes(32)
    text = box if isinstance(box, str) else compact(box)
    body = compact({**clear, "wraps": b64(wrap(ephemeral, content_key, associated, readers)),
                    "box": b64(seal(content_key, nonce, associated, text.encode()))})
    return body, {"contentKey": content_key.hex(), "nonce": nonce.hex(),
                  "ephemeral": ephemeral.hex()}


def associated_data(coordinator, clear):
    numbers = [str(clear.get(k)) for k in ("created", "rev", "number")]
    return ":".join([coordinator, *numbers]).encode()


def records(text, size):
    data = unb64(text)
    if len(data) % size:
        raise ValueError("a list with a broken end")
    return [data[i:i + size] for i in range(0, len(data), size)]


def known(value, *names):
    """The members of an object that the document names, in its order."""
    return {name: value[name] for name in names}


def read_state(body, coordinator, secret=None):
    """A state in plain words: what stands in the clear, and the box too if `secret` opens it."""
    clear = json.loads(body)
    if (clear["app"], clear["type"], clear["version"]) != ("ynotbit", "group-state", 1):
        raise ValueError("no state")
    private = clear["kind"] == "private"
    state = known(clear, "created", "rev", "number", "kind", "closed", "requests")
    state["name"] = clear.get("name", "")
    if "restored" in clear:
        state["restored"] = known(clear["restored"], "rev", "sha256", "next")
    associated = associated_data(coordinator, clear)
    key = unwrap(unb64(clear["wraps"]), associated, secret) if secret else None
    box = json.loads(unseal(key, associated, unb64(clear["box"]))) if key else None
    state["opened"] = box is not None
    words = box if private and not state["name"] else clear
    if words is not None:
        state.update({"title": words["title"], "about": words["about"]})
    source = box if private else clear
    if source is None:
        return state
    owner = known(source["owner"], "address", "signing", "encryption", "signature")
    if not owner_valid(owner, coordinator, state["created"]):
        raise ValueError("no owner")
    state.update({"owner": owner, "admins": source["admins"],
                  "limits": capped(source["limits"]),
                  "applied": [t.hex() for t in records(source["applied"], 8)],
                  "held": [t.hex() for t in records(source["held"], 8)]})
    if private:
        state.update({"history": box["history"], "chan": known(box["chan"], "key", "signing"),
                      "members": [
                          {"address": address_text(m[0], m[1:21]),
                           "encryption": b64(m[21:54]) if any(m[21:54]) else "",
                           "day": int.from_bytes(m[54:56], "big"), "by": box["by"][m[56]]}
                          for m in records(box["members"], 57)]})
    else:
        state["members"] = [{"address": address_text(m[0], m[1:21]),
                             "day": int.from_bytes(m[21:23], "big")}
                            for m in records(clear["members"], 23)]
        for member, place in zip(state["members"], unb64(box["letIn"]) if box else []):
            member["by"] = box["by"][place]
    if box:
        state["banned"] = [{"address": address_text(b[0], b[1:21]), "by": box["by"][b[21]]}
                           for b in records(box["banned"], 22)]
        if "server" in box:
            state["server"] = box["server"]
    return state


# ---- The rules for the list --------------------------------------------------------------------

MOST_MEMBERS = {"private": 200, "public": 1000}
MOST_BANNED = 500
MOST_APPLIED = 2000
MOST_HELD = 100  # for each admin


ACTS = ("add", "remove", "ban", "unban", "leave")


class Statement:
    """What one person says about the list: `time` in milliseconds, `arrived` in seconds."""

    def __init__(self, act, author, id, time, arrived, address):
        self.act, self.author, self.id = act, author, id
        self.time, self.arrived, self.address = time, arrived, address
        self.made = time // 1000
        self.tag = sha256(author.encode() + id)[:8]
        # Of two statements the later one is higher.
        self.order = time, self.tag, ACTS.index(act), address, author
        self.says = author, self.tag, time, act, address

    def again(self, arrived):
        """A copy that comes at another time."""
        return Statement(self.act, self.author, self.id, self.time, arrived, self.address)


class Group:
    """What the rules need of a state. `banned` is None where the box is closed."""

    def __init__(self, kind, owner, admins, members, banned, limits=None, applied=(), held=(),
                 history=True):
        self.kind, self.owner, self.admins, self.history = kind, owner, list(admins), history
        self.members = dict(members)  # address: (day of joining, who let them in)
        self.banned = None if banned is None else dict(banned)  # address: who banned them
        self.limits, self.applied, self.held = limits or LIMITS, list(applied), list(held)

    def copy(self):
        return Group(self.kind, self.owner, self.admins, self.members, self.banned, self.limits,
                     self.applied, self.held, self.history)

    def lists(self):
        return set(self.admins), self.members, self.banned

    def shows(self, s):
        """Whether the list is already what a statement asks for."""
        if s.act == "add":
            return s.address in self.members
        if s.act == "unban":
            return self.banned is None or s.address not in self.banned
        if s.act == "ban" and self.banned is not None and s.address not in self.banned:
            return False
        return s.address not in self.members

    def allows(self, s):
        """Whether its author may ask for that, if they are the owner or an admin or leave."""
        if s.address == self.owner:
            return False
        if s.act == "leave" or s.author == self.owner:
            return True
        if s.act == "unban":
            return (self.banned or {}).get(s.address) != self.owner
        return s.act == "add" or s.address not in self.admins


OUT = ("remove", "ban", "leave")


def fates_of(state, published, statements, allow=None, refuse=()):
    """What becomes of each statement: ignored, done, refused, waits or counts. `allow` has the tags
    that the owner has allowed, each with the second when that was."""
    allow = allow or {}
    first = {}
    for s in sorted(statements, key=lambda s: s.arrived):
        first.setdefault(s.says, s)
    if len(first) < len(statements):  # a copy is no other statement
        fates = fates_of(state, published, list(first.values()), allow, refuse)
        return {s: fates[first[s.says]] for s in statements}

    def allowed(s):
        return s.tag in allow and s.arrived <= allow[s.tag]

    bosses = [state.owner, *state.admins]
    named = {s.address for s in statements if s.act == "add" and s.author in bosses}

    fates = {}
    for s in statements:
        heard = s.author in state.members or s.author in named if s.act == "leave" \
            else s.author in bosses
        if not heard or s.made < published - LIFE:
            fates[s] = "ignored"
        elif s.tag in state.applied:
            fates[s] = "done"
        elif not state.allows(s) or s.tag in refuse:
            fates[s] = "refused"
        elif s.made <= published and state.shows(s):
            fates[s] = "done"
        elif s.author in state.admins and s.act in ("add", "remove", "ban") \
                and s.tag in state.held and not allowed(s):
            fates[s] = "waits"
        else:
            fates[s] = "counts"

    # What one admin may do in a day. What the state has taken in keeps its place, also when it is
    # too old by now or was refused since. What else is too old has one behind it. What the state
    # holds has none.
    def taken_in(s):
        return fates[s] == "done" or fates[s] in ("ignored", "refused") and state.shows(s)

    limits = state.limits["admin"]
    for admin in state.admins:
        for acts, most in ((("add",), limits["add"]),
                           (("remove", "ban"), max(limits["removeMin"], len(state.members)
                                                   * limits["removePercent"] // 100))):
            days = {}
            for s in statements:
                if s.author == admin and s.act in acts and \
                        (fates[s] in ("ignored", "counts") or taken_in(s)):
                    days.setdefault(s.arrived // DAY, []).append(s)
            for of_day in days.values():
                people = []
                for s in sorted(of_day, key=lambda s: (not taken_in(s), s.arrived, s.order)):
                    if s.address not in people:
                        people.append(s.address)
                    if fates[s] == "counts" and not allowed(s) and \
                            people.index(s.address) >= most:
                        fates[s] = "waits"

    # An admin whom the owner is putting out has no more say.
    for admin in state.admins:
        words = [s for s in statements if s.author == state.owner and s.address == admin
                 and s.act != "unban" and fates[s] in ("done", "counts")]
        last = max(words, key=lambda s: s.order, default=None)
        if last and last.act != "add" and fates[last] == "counts":
            for s in statements:
                if s.author == admin and s.act != "leave" and fates[s] in ("counts", "waits"):
                    fates[s] = "ignored"
    return fates


def after(state, published, statements, allow=None, refuse=()):
    """The state with the statements that count, and what became of each."""
    fates = fates_of(state, published, statements, allow, refuse)
    out = state.copy()
    out.banned = out.banned or {}

    def opinions(address, acts, against):
        """Those who are against, those who are for and what was done for the person, by what each
        said last."""
        said = sorted((s for s in statements if s.address == address and s.act in acts
                       and fates[s] in ("done", "counts")), key=lambda s: s.order)
        settled = max((s.order for s in said if s.act in against and fates[s] == "done"),
                      default=(0,))
        last = {s.author: s for s in said}.values()
        new = sorted((s for s in last if fates[s] == "counts"), key=lambda s: s.order)
        return [s for s in new if s.act in against], \
            [s for s in new if s.act not in against and s.order > settled], \
            [s for s in last if s.act not in against and fates[s] == "done"]

    entering, banning = [], []
    for x in {s.address for s in statements}:
        outs, ins, been_in = opinions(x, ("add", *OUT), OUT)
        # Whoever leaves and is let in again later is back, also when the state knows that already.
        outs = [s for s in outs
                if s.act != "leave" or not any(i.order > s.order for i in ins + been_in)]
        bans, lifts, _ = opinions(x, ("ban", "unban"), ("ban",))
        if outs or bans:
            out.members.pop(x, None)
            out.admins = [a for a in out.admins if a != x]
        if bans:
            owners = any(s.author == state.owner for s in bans)
            if owners or x not in out.banned:
                banning.append((bans[0].order, x, state.owner if owners else bans[0].author))
        elif lifts:
            out.banned.pop(x, None)
        if ins and not outs and not bans and x not in out.members:
            entering.append((ins[0].order, x, ins[0].author))
    for _, x, by in sorted(banning):
        if x in out.banned or len(out.banned) < MOST_BANNED:
            out.banned[x] = by
    for (time, *_), x, by in sorted(entering):
        if x not in out.banned and len(out.members) < MOST_MEMBERS[state.kind]:
            out.members[x] = (time // 1000 // DAY, by)
    if state.banned is None and not out.banned:
        out.banned = None
    return out, fates


def settle(state, draft, statements, fates, now, orders=()):
    """What the next state lists, whose list `draft` has; whether it takes a new number; whether
    there is a reason for it at all. `orders` are the owner's, as (time, tag)."""
    waiting, listed = {}, []
    for s in sorted(statements, key=lambda s: (s.arrived, s.order)):
        if s.made < now - LIFE or s.made <= now and draft.shows(s):
            continue
        if s.act == "leave" and fates[s] == "ignored" and s.author not in draft.members:
            continue
        if s.act != "leave" and s.author not in (draft.owner, *draft.admins):
            continue
        room = waiting.setdefault(s.author, set())
        if fates[s] == "waits" and draft.allows(s) and \
                (s.order in room or len(room) < MOST_HELD):
            room.add(s.order)
        else:
            listed.append((s.time, s.tag))
    listed += [(time, tag) for time, tag in orders if time // 1000 >= now - LIFE]
    known = {s.tag for s in statements} | {tag for _, tag in orders}
    applied = [t for t in state.applied if t not in known] + [t for _, t in sorted(listed)]
    held = [t for t in state.held if t not in known] + \
        [w[1] for w in sorted(w for of_one in waiting.values() for w in of_one)]
    applied = list(dict.fromkeys(applied))[-MOST_APPLIED:]
    held = list(dict.fromkeys(held))
    gone, new = set(state.members) - set(draft.members), set(draft.members) - set(state.members)
    # Whoever was let in may have got the key at once, also if no state ever has them.
    keyed = {s.address for s in statements if s.act == "add" and fates[s] in ("counts", "refused")}
    moves = state.kind != draft.kind or draft.kind == "private" and \
        bool(gone or new and not draft.history or keyed - {*state.members, *draft.members})
    due = moves or state.lists() != draft.lists() or \
        not set(applied) <= set(state.applied) or not set(held) <= set(state.held)
    return applied, held, moves, due


# ---- The rules for an object from the chan -----------------------------------------------------


def life_of(cmd):
    return {"chat": WEEK, "asks": WEEK, "request": WEEK, "accept": 4 * DAY, "key": 4 * DAY,
            "state": 4 * DAY}.get(cmd, LIFE)


def placed_at(cmd, sent, expires, arrived):
    """The moment a message counts for, in seconds: the one it names, within bounds."""
    return min(max(sent // 1000, expires - life_of(cmd)), arrived)


def judge(group, cmd, sender, sent, expires, arrived, size, taken):
    """What becomes of an object: drop, former, over or take. `sent` is the time it gives itself,
    in milliseconds. `taken` counts what of the sender was taken before, for (part, unit, which)."""
    owner, admins, members = group["owner"], group["admins"], group["members"]
    private = group["kind"] == "private"
    placed = placed_at(cmd, sent, expires, arrived)
    if sender == group["chan"]:
        return "drop"
    if group["left"] is not None and expires > group["left"] + life_of(cmd) + WEEK:
        return "drop"
    if group["closed"] and (cmd in ("request", "asks") or placed > group["published"]):
        return "drop"
    was = group["former"].get(sender)
    if cmd == "asks":
        return "take" if private and sender in (owner, group["coordinator"]) else "drop"
    if cmd == "request":
        # Into the chan of a public group, or to the coordinator of a private one.
        good = private == group["toCoordinator"] and group["boss"] and group["requests"] \
            and sender not in members and sender not in (group["banned"] or {}) \
            and expires <= arrived + WEEK + GRACE
        return "take" if good else "drop"
    if cmd in ("add", "remove", "ban", "unban", "hide", "unhide", "leave"):
        if cmd == "leave":
            good = sender in members or was is not None
        elif cmd in ("hide", "unhide"):
            good = sender == owner or sender in admins
        else:  # an admin who has left since is still heard: the rules for the list decide
            good = sender == owner or sender in group["stateAdmins"]
        return "take" if good and sent // 1000 <= expires - LIFE + GRACE else "drop"
    if cmd not in ("chat", "post"):
        return "drop"
    if sender not in members:
        return "former" if was is not None and placed < was else "drop"
    most = group["limits"][cmd]
    day = most["day"]
    if sender != owner and sender not in admins and placed // DAY < members[sender] + 7:
        day = min(day, most["first"])
    room = taken.get((cmd, "hour", placed // HOUR), 0) < most["hour"] and \
        taken.get((cmd, "day", placed // DAY), 0) < day
    return "take" if room and size <= most["bytes"] else "over"


# ---- The vectors of the format -----------------------------------------------------------------


def keys_of(person):
    return {"address": person.address, "signing": person.signing.hex(),
            "encryption": person.encryption.hex(), "signingKey": b64(person.signing_key),
            "encryptionKey": b64(person.encryption_key)}


# Each row is one group: its titles all have one form.
TITLES = [
    ["Friends", " friends ", "FRIENDS", "Fri\u00adends", "\u200bfriends\ufeff"],
    ["Ｆｕｌｌ ｗｉｄｔｈ", "full width"],
    ["Bitmessage talk", "bitmessage   talk", "Bitmessage\u00a0Talk", "BITMESSAGE\u2003\u3000TALK"],
    ["Café d’été", "Cafe\u0301 d’e\u0301te\u0301", "CAFÉ D’ÉTÉ"],
    ["Straße", "STRASSE", "strasse", "Stra\u1e9ee"],
    ["Друзья", "ДРУЗЬЯ", "друзья"],
    ["Ёлка", "Е\u0308ЛКА"],
    ["ΟΔΟΣ", "οδος", "οδοσ"],
    ["한국", "\u1112\u1161\u11ab\u1100\u116e\u11a8"],
    ["データ", "ﾃﾞｰﾀ", "テ\u3099ータ"],
    ["№ 5", "No 5", "ｎｏ　５"],
    ["\ufb01sh", "FISH"],
    ["İstanbul", "i\u0307stanbul"],
    ["❤\ufe0f and ❤", "❤ AND ❤\ufe0e"],
    ["👨\u200d👩\u200d👧", "👨👩👧"],
    ["e\u0323\u0301", "é\u0323", "ẹ\u0301"],
    ["ﷺ"],
    ["x" * 64],
    ["ж" * 64],
]

BAD_TITLES = [
    ["", "empty"], ["   ", "empty"], ["\u200b\u00ad", "empty"], ["\u3000", "empty"],
    ["x" * 65, "long"], ["ж" * 65, "long"], ["one\ntwo", "character"], ["one\ttwo", "character"],
    ["one\u2028two", "character"], ["one\u2029two", "character"], ["one\0", "character"],
    ["one\u0085two", "character"], ["one\u007f", "character"], ["\u0378", "character"],
    ["\ue000", "character"], ["\ufffe", "character"], ["\U000e0fff", "character"],
    ["\U0010ffff", "character"], ["\u05ff", "character"],
]


def format_vectors():
    dice = Dice(b"groups")
    names = ("alice", "ben", "carol", "dave", "erin", "zoe")
    people = {n: Person(n.encode(), 3 if n == "erin" else 4) for n in names}
    alice, ben, erin, dave = (people[n] for n in ("alice", "ben", "erin", "dave"))
    created = 1797552000
    vectors = {
        "about": "Test vectors for docs/groups.md, made by tests/group_vectors.py. Bytes are in "
                 "hexadecimal, or in base64 where the format has them so. An `encryption` of a member "
                 "that is empty is a key that the coordinator does not have.",
        "unicode": {"version": UNICODE_VERSION, "sha256": UNICODE_DIGEST},
        "titles": [], "badTitles": [{"title": t, "fault": f} for t, f in BAD_TITLES],
        "people": {name: keys_of(p) for name, p in people.items()},
    }
    for same in TITLES:
        forms = {title_form(t) for t in same}
        assert len(forms) == 1, (same, forms)
        vectors["titles"].append({"form": forms.pop(), "titles": same})

    # One of each kind fits at the first try: c = 0.
    vectors["coordinators"] = []
    for owner, title in (("alice", "Friends"), ("alice", "Друзья"), ("erin", "Friends"),
                         ("alice", "Music")):
        made, c = coordinator_of(people[owner], title)
        vectors["coordinators"].append({"owner": owner, "title": title, "c": c, **keys_of(made)})
    friends, _ = coordinator_of(alice, "Friends")

    members = [people[n].address for n in ("alice", "ben", "carol", "erin")]
    vectors["privateChans"] = []
    for number, inside in ((1, members), (2, members), (2, members[:3]), (2**40, members[:1]),
                           (94, members)):
        chan, c = private_chan(friends, created, number, inside)
        vectors["privateChans"].append({"created": created, "number": number, "members": inside,
                                        "list": list_hash(inside).hex(), "c": c, **keys_of(chan)})
    vectors["publicChans"] = []
    for made, number in ((created, 1), (created, 2), (created + 1, 1), (created, 9)):
        chan, c = public_chan(friends.address, made, number)
        vectors["publicChans"].append({"created": made, "number": number, "c": c, **keys_of(chan)})
    for rows in ("coordinators", "privateChans", "publicChans"):
        assert vectors[rows][-1]["c"] == 0

    vectors["owners"] = []
    for name, made in (("alice", created), ("erin", created + 5)):
        record = owner_record(people[name], friends.address, made)
        r_s = unb64(record["signature"])
        other = b64(r_s[:32] + be(N - int.from_bytes(r_s[32:], "big"), 32))
        assert owner_valid(record, friends.address, made)
        assert owner_valid({**record, "signature": other}, friends.address, made)
        vectors["owners"].append({"owner": name, "created": made, "record": record,
                                  "otherSignature": other,
                                  "signed": owner_bytes(record["address"], friends.address,
                                                        made).hex()})

    associated = f"{friends.address}:{created}:17:8"
    content_key, nonce, ephemeral = dice.bytes(32), dice.bytes(24), dice.bytes(32)
    readers = [ben, friends, alice, erin]
    wraps = wrap(ephemeral, content_key, associated.encode(), [r.encryption_key for r in readers])
    assert all(unwrap(wraps, associated.encode(), r.encryption) == content_key for r in readers)
    assert unwrap(wraps, associated.encode(), dave.encryption) is None
    text = '{"by":["Привет"]}'
    vectors["seal"] = {
        "associated": associated, "contentKey": content_key.hex(), "nonce": nonce.hex(),
        "ephemeral": ephemeral.hex(), "readers": [b64(r.encryption_key) for r in readers],
        "secrets": [r.encryption.hex() for r in readers], "stranger": dave.encryption.hex(),
        "wraps": wraps.hex(), "text": text,
        "box": seal(content_key, nonce, associated.encode(), text.encode()).hex()}
    # The cipher itself, against a vector that others made (draft-irtf-cfrg-xchacha, A.3.1).
    assert aead(bytes(range(0x80, 0xA0)), bytes(range(0x40, 0x58)),
                bytes.fromhex("50515253c0c1c2c3c4c5c6c7"),
                b"Ladies and Gentlemen of the class of '99: If I could offer you only one tip for "
                b"the future, sunscreen would be it.")[-16:].hex() == \
        "c0875924c1c7987947deafd8780acf49"

    vectors.update(state_vectors(dice, people, friends, created))
    vectors["messages"], vectors["badMessages"] = message_vectors(people, friends, created)
    return vectors


def state_vectors(dice, people, friends, created):
    first = created // DAY
    alice, ben, dave = people["alice"], people["ben"], people["dave"]

    def member(name, day, by):
        return {"address": people[name].address, "encryption": b64(people[name].encryption_key),
                "day": day, "by": people[by].address}

    def banned(**who):
        return [{"address": people[x].address, "by": people[by].address} for x, by in who.items()]

    everybody = [member("alice", first, "alice"), member("ben", first, "alice"),
                 member("carol", first + 3, "ben"), member("erin", first + 9, "alice")]
    chan, _ = private_chan(friends, created, 8, [m["address"] for m in everybody])
    common = {"created": created, "rev": 17, "number": 8, "closed": False, "requests": True,
              "name": "+friends", "title": "Friends", "about": "Old friends",
              "owner": owner_record(alice, friends.address, created), "admins": [ben.address],
              "members": everybody, "banned": banned(dave="ben"), "limits": LIMITS,
              "applied": [], "held": []}
    private = {**common, "kind": "private", "history": True,
               "chan": {"key": b64(chan.encryption), "signing": b64(chan.signing_key)}}
    public = {**common, "kind": "public"}
    # It has been public, and so the coordinator does not have everybody's key.
    next_chan, _ = private_chan(friends, created, 9, [m["address"] for m in everybody])
    chan, _ = private_chan(friends, created, 1, [alice.address])
    cases = [
        ("a private group with a name", "carol",
         {**private, "applied": ["0102030405060708", "1112131415161718"],
          "held": ["2122232425262728"]}),
        ("a private group without a name, on a server, after a gap", "erin",
         {**private, "name": "", "about": "", "rev": 1018, "history": False, "banned": [],
          "requests": False, "server": b64(bytes(range(8))),
          "restored": {"rev": 17, "sha256": b64(sha256(b"an earlier state")), "next": 1018}}),
        ("a public group", "ben",
         {**public, "about": "Для всех\n\"“”\" \\ /", "applied": ["0102030405060708"],
          "banned": banned(dave="alice", zoe="ben"), "limits": {**LIMITS, "keyChanges": 0}}),
        ("a public group without a name, closed", "alice",
         {**public, "name": "", "about": "", "closed": True, "admins": [],
          "members": everybody[:1], "banned": []}),
        ("the first state of a group", "alice",
         {**private, "rev": 1, "number": 1, "name": "", "admins": [], "members": everybody[:1],
          "banned": [], "chan": {"key": b64(chan.encryption), "signing": b64(chan.signing_key)}}),
        ("a private group that was public, with an admin and a member whose keys nobody knows yet",
         "erin", {**private, "rev": 18, "number": 9,
                  "members": [{**m, "encryption": ""} if m["address"] in
                              (ben.address, people["carol"].address) else m for m in everybody],
                  "chan": {"key": b64(next_chan.encryption),
                           "signing": b64(next_chan.signing_key)}}),
    ]
    good = []
    for about, reader, state in cases:
        clear, box = state_parts(state)
        body, drawn = seal_state(clear, box, readers_of(state, friends), friends.address, dice)
        opened = read_state(body, friends.address, people[reader].encryption)
        closed = read_state(body, friends.address)
        assert opened == read_state(body, friends.address, friends.encryption)
        assert closed == read_state(body, friends.address, dave.encryption)
        assert opened["opened"] and not closed["opened"]
        for m in state["members"] if state["kind"] == "private" else []:
            theirs = next(p for p in people.values() if p.address == m["address"]).encryption
            assert read_state(body, friends.address, theirs)["opened"] == bool(m["encryption"])
        good.append({"about": about, "reader": reader, "body": body, "drawn": drawn,
                     "sha256": sha256(body.encode()).hex(), "opened": opened, "closed": closed})
    vectors = {"states": good, "otherStates": [],
               "badStates": bad_states(dice, people, friends, private, public)}

    # What ynotbit would not write so, and a reader takes all the same.
    def backwards(value):
        """The same JSON with the members in another order, and with some that nobody knows."""
        if not isinstance(value, dict):
            return value
        turned = {k: backwards(v) for k, v in reversed(value.items())}
        return {"later": [1, {"box": None}], **turned}

    high = {part: {k: v * 1000 for k, v in most.items()} if isinstance(most, dict) else most + 1
            for part, most in HIGHEST.items()}
    for about, reader, state, change in (
            ("the first state with its members in another order, and with some that nobody knows",
             "carol", cases[0][2], backwards),
            ("limits that are too high count as the highest allowed", "ben",
             {**public, "limits": high}, dict),
            ("more words than a writer takes", "carol", {**private, "about": "word " * 200}, dict),
            ("admins and names in another order, and a name that nothing points to", "carol",
             {**private, "admins": [people["carol"].address, ben.address],
              "by": [people[name].address for name in ("alice", "zoe", "ben")]}, dict)):
        clear, box = (change(part) for part in state_parts(state))
        body, _ = seal_state(clear, box, readers_of(state, friends), friends.address, dice)
        vectors["otherStates"].append({
            "about": about, "reader": reader, "body": body, "sha256": sha256(body.encode()).hex(),
            "opened": read_state(body, friends.address, people[reader].encryption),
            "closed": read_state(body, friends.address)})
    assert vectors["otherStates"][0]["opened"] == good[0]["opened"]
    return vectors


def bad_states(dice, people, friends, private, public):
    """States with one thing wrong, sealed as they should be, so that only that thing is wrong.
    `hidden` says that it takes the box to see it: whoever cannot open that takes the state."""
    few = private["members"][:3]
    small = {"private": {**private, "about": "", "members": few},
             "public": {**public, "about": "", "members": few}}
    alice, ben, carol = (people[n] for n in ("alice", "ben", "carol"))
    other = Person(b"another coordinator").address
    zoe = people["zoe"].address

    def put(part, key, value):
        return lambda parts: parts[part].__setitem__(key, value)

    def drop(part, key):
        return lambda parts: parts[part].pop(key)

    def deep(part, one, two, value):
        return lambda parts: parts[part].__setitem__(one, {**parts[part][one], two: value})

    def rows(part, key, size, change):
        def do(parts):
            data = change(records(parts[part][key], size))
            parts[part][key] = b64(b"".join(data))
        return do

    def last_byte(value):
        return lambda r: r[:-1] + [r[-1][:-1] + bytes([value])]

    def version_5(r):
        return [b"\5" + r[0][1:], *r[1:]]

    cases = [
        ("public", "another version", put(0, "version", 2)),
        ("public", "another type", put(0, "type", "group")),
        ("public", "made at no time", put(0, "created", 0)),
        ("public", "no rev", drop(0, "rev")),
        ("public", "a rev that is no whole number", put(0, "rev", 1.5)),
        ("public", "a rev in words", put(0, "rev", "17")),
        ("public", "a number too high for JSON", put(0, "number", 2**53)),
        ("public", "a kind nobody knows", put(0, "kind", "secret")),
        ("public", "closed in words", put(0, "closed", "no")),
        ("public", "requests not said", drop(0, "requests")),
        ("public", "a name without its sign", put(0, "name", "friends")),
        ("public", "no title", drop(0, "title")),
        ("public", "a title of two lines", put(0, "title", "a\nb")),
        ("public", "no words about it", drop(0, "about")),
        ("public", "a gap that does not say what comes after",
         put(0, "restored", {"rev": 17, "sha256": b64(bytes(32))})),
        ("public", "a gap after nothing",
         put(0, "restored", {"rev": 17, "sha256": b64(bytes(31)), "next": 1018})),
        ("public", "members with a broken end", rows(0, "members", 23, lambda r: r + [b"\4"])),
        ("public", "a member twice", rows(0, "members", 23, lambda r: r[:1] + r)),
        ("public", "members out of order", rows(0, "members", 23, lambda r: r[::-1])),
        ("public", "a member of address version 5", rows(0, "members", 23, version_5)),
        ("public", "an owner who is no member", rows(0, "members", 23, lambda r: [
            m for m in r if m[:21] != address_bytes(alice.address)])),
        ("public", "an admin who is no member", put(0, "admins", [zoe])),
        ("public", "an admin twice", put(0, "admins", [ben.address] * 2)),
        ("public", "the owner as an admin", put(0, "admins", [alice.address])),
        ("public", "an admin who is no address", put(0, "admins", ["BM-ben"])),
        ("public", "an owner who signed for another group",
         put(0, "owner", owner_record(alice, other, private["created"]))),
        ("public", "an owner who signed for another time",
         put(0, "owner", owner_record(alice, friends.address, private["created"] + 1))),
        ("public", "an owner with the keys of somebody else",
         put(0, "owner", owner_record(ben, friends.address, private["created"], alice.address))),
        ("public", "limits without a number", deep(0, "limits", "keyChanges", None)),
        ("public", "a limit below nothing",
         deep(0, "limits", "chat", {**LIMITS["chat"], "hour": -1})),
        ("public", "a limit that is no whole number",
         deep(0, "limits", "admin", {**LIMITS["admin"], "add": 0.5})),
        ("public", "a limit left out",
         deep(0, "limits", "post", {"hour": 5, "day": 20, "first": 3})),
        ("public", "applied with a broken end", put(0, "applied", b64(bytes(9)))),
        ("public", "held that is no base64", put(0, "held", "AAECAwQFBgc")),
        ("public", "a box without by", drop(1, "by")),
        ("public", "by that does not begin with the owner",
         put(1, "by", [ben.address, alice.address])),
        ("public", "a member let in by nobody", put(1, "letIn", b64(bytes([0, 0, 9])))),
        ("public", "not everybody let in", put(1, "letIn", b64(bytes(2)))),
        ("public", "a ban by nobody", rows(1, "banned", 22, last_byte(7))),
        ("public", "somebody banned twice", rows(1, "banned", 22, lambda r: r * 2)),
        ("private", "a member who is banned",
         put(1, "banned", b64(address_bytes(carol.address) + b"\0"))),
        ("private", "members with a broken end", rows(1, "members", 57, lambda r: r + [b"\4"])),
        ("private", "a member with a key that is none",
         rows(1, "members", 57, lambda r: [r[0][:21] + b"\2" + b"\xff" * 32 + r[0][54:], *r[1:]])),
        ("private", "a member let in by nobody", rows(1, "members", 57, last_byte(9))),
        ("private", "no word on the history", drop(1, "history")),
        ("private", "a chan with a key of zeros", deep(1, "chan", "key", b64(bytes(32)))),
        ("private", "a chan without a public key", deep(1, "chan", "signing", b64(b"\2" * 32))),
        ("private", "no owner", drop(1, "owner")),
        ("private", "a server with a short mark", put(1, "server", b64(bytes(7)))),
    ]
    bad = []
    for kind, why, change in cases:
        parts = state_parts(small[kind])
        change(parts)
        body, _ = seal_state(*parts, readers_of(small[kind], friends), friends.address, dice)
        hidden = parts[0] == state_parts(small[kind])[0]
        assert not hidden or not read_state(body, friends.address)["opened"]
        bad.append({"why": why, "kind": kind, "hidden": hidden, "body": body})
    # And with the wrapping broken.
    clear, box = state_parts(small["private"])
    readers = readers_of(small["private"], friends)
    body, drawn = seal_state(clear, box, readers, friends.address, dice)
    whole = json.loads(body)
    wraps = unb64(whole["wraps"])
    nothing = seal(bytes.fromhex(drawn["contentKey"]), bytes.fromhex(drawn["nonce"]),
                   associated_data(friends.address, clear), b"")
    for why, hidden, change in (
            ("wraps with a broken end", False, {"wraps": b64(wraps[:-1])}),
            ("wraps for nobody", False, {"wraps": b64(wraps[:33])}),
            ("wraps without a point in front", False, {"wraps": b64(b"\5" + wraps[1:])}),
            ("a box too short to be one", False, {"box": b64(bytes(39))}),
            ("a box with nothing in it", True, {"box": b64(nothing)}),
            ("a box that was changed", True, {"box": whole["box"][:-4] + "AAAA"}),
            ("no box", False, {"box": None})):
        bad.append({"why": why, "kind": "private", "hidden": hidden,
                    "body": compact({**whole, **change})})
    body, _ = seal_state(clear, "Hello", readers, friends.address, dice)
    bad.append({"why": "a box of words", "kind": "private", "hidden": True, "body": body})
    return bad


def message_vectors(people, friends, created):
    ben, dave = people["ben"], people["dave"]

    def message(cmd, **members):
        return compact({"app": "ynotbit", "type": "group", "version": 1, "cmd": cmd,
                        "group": friends.address, **members})

    id, when = b64(bytes(range(8))), created * 1000 + 250
    said = {"id": id, "time": when}
    keys = {"address": dave.address, "signing": b64(dave.signing_key),
            "encryption": b64(dave.encryption_key)}
    good = [
        message("chat", sent=when, format="markdown", body="Привет, *all*\n\"“”\" \\ \t."),
        message("post", sent=when, format="markdown", subject="0.9.1 is out", body="Text"),
        message("add", **said, **keys),
        message("remove", **said, address=dave.address),
        message("ban", **said, address=dave.address),
        message("unban", **said, address=dave.address),
        message("leave", **said),
        message("hide", **said, messages=b64(sha256(b"one"))),
        message("unhide", **said, messages=b64(sha256(b"one") + sha256(b"two"))),
        message("asks", **keys, words="I write a client.\nMay I join?", until=created + WEEK),
        message("request", words="I write a client.\nMay I join?"),
        message("accept", token=b64(bytes(range(16)))),
        message("key", state=b64(sha256(b"state")), key=b64(bytes(range(32)))),
        message("owner", title="Friends"),
        message("state", object=b64(bytes(range(200)))),
        message("order", **said, changeKey=True),
        message("order", **said, admins=[ben.address], name="+friends", about="", requests=False,
                history=True, limits=LIMITS, kind="public", allow=b64(bytes(16)),
                refuse=b64(bytes(range(8))),
                undo={"admin": ben.address, "since": created, "except": [dave.address]},
                takeOver=b64(sha256(b"state")), changeKey=True, close=True),
        message("order", **said, name=""),
        message("order", **said, admins=[],
                undo={"admin": ben.address, "since": created, "except": []}),
    ]
    chat, add, hide = good[0], good[2], good[7]
    invite = {"v": 1, "cmd": "invite", "group": friends.address, "title": "Friends",
              "name": "+friends", "kind": "private", "token": b64(bytes(range(16)))}
    bare = {k: v for k, v in invite.items() if k != "name"}
    recover = {"app": "ynotbit", "type": "group-recover", "version": 1, "created": 0, "rev": 0}
    texts = {
        "messages": good,
        "invites": ["group: " + compact(invite),
                    "Come in.\n\ngroup: " + compact({**bare, "kind": "public"})],
        "recovers": [compact(recover), compact({**recover, "created": created, "rev": 17})],
    }
    one, two = b64(sha256(b"one")), b64(sha256(b"one") + sha256(b"two"))
    bad = {
        "messages": [
            (chat.replace('"version":1', '"version":2'), "another version"),
            (chat.replace('"type":"group"', '"type":"chat"'), "another type"),
            (chat.replace(friends.address, "BM-friends"), "a group that is no address"),
            (chat.replace('"cmd":"chat"', '"cmd":"cat"'), "a command nobody knows"),
            (chat.replace("markdown", "html"), "another format"),
            (message("chat", sent=when, format="markdown", body=" \n"), "a chat without words"),
            (message("chat", sent=0, format="markdown", body="x"), "sent at no time"),
            (message("chat", sent=1.5, format="markdown", body="x"), "half a millisecond"),
            (message("chat", format="markdown", body="x"), "a chat that does not say when"),
            (message("post", sent=when, format="markdown", subject="a\nb", body="x"),
             "a subject of two lines"),
            (message("post", sent=when, format="markdown", subject=" ", body=""), "an empty post"),
            (message("post", sent=when, format="markdown", body="x"), "a post without a subject"),
            (add.replace(b64(dave.signing_key), b64(ben.signing_key)),
             "keys that do not make the address"),
            (add.replace(id, b64(bytes(7))), "an id that is too short"),
            (add.replace(id, id.rstrip("=")), "base64 without its end"),
            (add.replace(id, id[:-2] + "d="), "base64 with bits left over"),
            (add.replace(id, id[:4] + "\\n" + id[4:]), "base64 with a line break in it"),
            (add.replace(str(when), "0"), "a statement made at no time"),
            (message("add", **said, address=dave.address), "somebody let in without keys"),
            (message("remove", **said), "nobody to remove"),
            (hide.replace(one, two), "two messages to hide"),
            (message("unhide", **said, messages=""), "nothing to show"),
            (message("unhide", **said, messages=b64(bytes(32 * 101))), "101 messages to show"),
            (message("asks", **keys, words="x"), "a request that never runs out"),
            (message("request", words="ж" * 501), "a request of 501 characters"),
            (message("request", words=" "), "a request without words"),
            (message("accept", token=b64(bytes(15))), "a token that is too short"),
            (message("key", state=b64(bytes(32)), key=b64(bytes(31))), "a key that is too short"),
            (message("owner", title="a\nb"), "a title of two lines"),
            (message("state", object=""), "a state that is not there"),
            (message("order", **said), "an order for nothing"),
            (message("order", **said, kind="secret"), "a kind nobody knows"),
            (message("order", **said, name="friends"), "a name without its sign"),
            (message("order", **said, close=False), "an order not to close"),
            (message("order", **said, allow=""), "an order to allow nothing"),
            (message("order", **said, undo={"admin": ben.address, "except": []}),
             "an undo that does not say since when"),
            (chat[:-1], "a text that ends too early"),
            ("Hello", "words"),
        ],
        "invites": [
            ("Come in.", "words"),
            ("bot: " + compact(invite), "the line of a bot"),
            ("group: " + compact({**invite, "v": 2}), "another version"),
            ("group: " + compact({**invite, "cmd": "accept"}), "another command"),
            ("group: " + compact({**invite, "group": "BM-friends"}), "a group that is no address"),
            ("group: " + compact({**invite, "title": "\u200b"}), "a title that shows nothing"),
            ("group: " + compact({**invite, "name": "@friends"}), "the name of a person"),
            ("group: " + compact({**invite, "kind": "open"}), "a kind nobody knows"),
            ("group: " + compact({**invite, "token": b64(bytes(17))}), "a token that is too long"),
        ],
        "recovers": [
            (compact({**recover, "version": 2}), "another version"),
            (compact({**recover, "created": created}), "a group without a state"),
            (compact({**recover, "rev": -1}), "a rev below nothing"),
            (compact({**recover, "type": "group-state"}), "another type"),
        ],
    }
    return texts, {part: [{"text": t, "why": why} for t, why in rows]
                   for part, rows in bad.items()}


# ---- The vectors of the rules ------------------------------------------------------------------

NOW = 1797552000 + 100 * DAY + 14 * HOUR + 25 * 60


class Teller:
    """Turns the names of a case into addresses and back, and gives statements ids that count up."""

    def __init__(self, names):
        self.address, self.name = names, {a: n for n, a in names.items()}
        self.count = 0

    def say(self, act, author, about, time, arrived=None):
        self.count += 1
        return Statement(act, self.address[author], be(self.count, 8), int(time * 1000) + 5,
                         int(time if arrived is None else arrived), self.address[about])

    def lists(self, group):
        """The three lists in names, each in the order of the names."""
        return {"admins": sorted(self.name[a] for a in group.admins),
                "members": {self.name[a]: [day, self.name[by]] for a, (day, by) in
                            sorted(group.members.items(), key=lambda m: self.name[m[0]])},
                "banned": None if group.banned is None else
                {self.name[a]: self.name[by] for a, by in
                 sorted(group.banned.items(), key=lambda b: self.name[b[0]])}}

    def case(self, about, state, statements, published, now=NOW, allow=None, refuse=(), draft=None,
             orders=()):
        """One case with its result. `draft` changes the list as the owner's app does."""
        allow = allow or {}
        after_, fates = after(state, published, statements, allow, refuse)
        assert after(state, published, statements[::-1], allow, refuse)[0].lists() == after_.lists()
        next_ = after_.copy()
        if draft:
            draft(next_)
        case = {"about": about, "kind": state.kind, "history": state.history,
                "owner": self.name[state.owner], **self.lists(state),
                "limits": state.limits["admin"], "applied": [t.hex() for t in state.applied],
                "held": [t.hex() for t in state.held], "published": published,
                "statements": [[s.act, self.name[s.author], s.id.hex(), s.time, s.arrived,
                                self.name[s.address]] for s in statements],
                "allow": [[t.hex(), given] for t, given in allow.items()],
                "refuse": [t.hex() for t in refuse],
                "after": self.lists(after_), "fates": [fates[s] for s in statements]}
        if draft:
            case["draft"] = {"kind": next_.kind, **self.lists(next_)}
        if state.banned is not None:  # only who can open the box makes the next state
            applied, held, moves, due = settle(state, next_, statements, fates, now, orders)
            case["orders"] = [[time, tag.hex()] for time, tag in orders]
            case["next"] = {"now": now, "applied": [t.hex() for t in applied],
                            "held": [t.hex() for t in held], "moves": moves, "due": due}
            # The next state says it all: the same statements change nothing in it.
            settled = next_.copy()
            settled.applied, settled.held = applied, held
            again, fates = after(settled, now, statements)
            assert again.lists() == next_.lists(), about
            assert not any(settle(settled, again, statements, fates, now, orders)[2:]), about
        return case


def rule_vectors():
    people = ("alice", "ben", "carol", "dave", "erin", "frank", "gina", "henry")
    names = {n: Person(n.encode()).address for n in people + ("chan", "coordinator")}
    teller = Teller({n: names[n] for n in people})
    cases = [teller.case(*c[:3], **{"published": NOW - DAY, **(c[3] if len(c) > 3 else {})})
             for c in list_cases(teller)]
    return {"about": "Test vectors for the rules of docs/groups.md, made by "
                     "tests/group_vectors.py. People are called by their names. `cases` is about "
                     "the list: a statement is [what it asks for, author, id, its time in ms, "
                     "arrival in s, whom it is about], a member is a name with the day of joining "
                     "and who let them in, a ban a name with who made it, and `allow` has each tag "
                     "with the second when the owner allowed it. `chans` is about what an "
                     "app takes from a chan: a message is [command, sender, its time in ms, expiry "
                     "in s, arrival in s, bytes, result]. `admins` are those on the list there, "
                     "`stateAdmins` those of the newest state, `former` says when somebody went "
                     "out, and `published` is when a closed group was closed. With "
                     "`toCoordinator` the messages came to the coordinator and not into the chan.",
            "people": names, "cases": cases + random_cases(teller, 110),
            "chans": chan_cases(names)}


def list_cases(teller):
    A, say, t = teller.address, teller.say, NOW - HOUR

    def group(kind="private", admins=("ben", "carol"), members=("dave", "erin"), banned=None,
              limits=None, **more):
        """Alice's group. Everybody has been in it since day 100, let in by her."""
        return Group(kind, A["alice"], [A[a] for a in admins],
                     {A[m]: (100, A["alice"]) for m in ("alice", *admins, *members)},
                     None if banned == "closed" else
                     {A[x]: A[by] for x, by in (banned or {}).items()},
                     {**LIMITS, "admin": {**LIMITS["admin"], **(limits or {})}}, **more)

    yield "nothing said", group(), []
    yield "an admin lets somebody in", group(), [say("add", "ben", "frank", t)]
    yield "an admin lets somebody in who is in already", group(), [say("add", "ben", "dave", t)]
    yield "an admin puts a member out", group(), [say("remove", "ben", "dave", t)]
    yield "the owner puts an admin out, whose words count no more", group(), [
        say("add", "ben", "frank", t), say("remove", "alice", "ben", t + 60),
        say("remove", "ben", "dave", t + 120)]
    yield "the owner puts an admin out and lets them in again", group(), [
        say("remove", "alice", "ben", t), say("add", "alice", "ben", t + 60),
        say("remove", "ben", "dave", t + 120)]
    yield "the owner lifts a ban that an admin does not have, which changes nothing", group(), [
        say("unban", "alice", "ben", t), say("add", "ben", "frank", t + 60)]
    yield "an admin leaves, and what they said before still counts", group(), [
        say("add", "ben", "frank", t), say("leave", "ben", "ben", t + 60)]
    yield "somebody who is no admin says things", group(), [
        say("add", "dave", "frank", t), say("remove", "dave", "erin", t),
        say("ban", "frank", "erin", t)]
    yield "an admin against another admin and against the owner", group(), [
        say("remove", "ben", "carol", t), say("ban", "carol", "ben", t),
        say("ban", "ben", "alice", t)]
    yield "the owner cannot leave, and a stranger's leaving means nothing", group(), [
        say("leave", "alice", "alice", t), say("leave", "frank", "frank", t)]
    yield "somebody leaves, and is let in again", group(members=("dave", "erin", "frank")), [
        say("leave", "dave", "dave", t), say("add", "ben", "dave", t + 60),
        say("add", "ben", "erin", t), say("leave", "erin", "erin", t + 60),
        say("leave", "frank", "frank", t), say("remove", "carol", "frank", t),
        say("add", "ben", "frank", t + 60)]
    yield "two admins let people in, who leave in between and are in", group(), [
        say("add", "ben", "frank", t), say("leave", "frank", "frank", t + 30),
        say("add", "carol", "frank", t + 60), say("add", "carol", "gina", t),
        say("leave", "gina", "gina", t + 30), say("add", "ben", "gina", t + 60)]
    yield "one admin: what they said last counts", group(), [
        say("remove", "ben", "dave", t), say("add", "ben", "dave", t + 1),
        say("add", "ben", "frank", t), say("remove", "ben", "frank", t + 1)]
    yield "two admins: out wins over in, whoever was later", group(), [
        say("add", "ben", "frank", t + 1), say("remove", "carol", "frank", t),
        say("remove", "ben", "dave", t), say("add", "carol", "dave", t + 1)]
    yield "a removal the state has taken in does not stand in the way of a new admission", \
        group(members=("dave",)), [say("remove", "ben", "erin", NOW - 3 * DAY),
                                   say("add", "carol", "erin", t)]
    yield "a late copy of an old admission brings nobody back", group(members=("dave",)), [
        say("add", "ben", "erin", NOW - 4 * DAY), say("remove", "carol", "erin", NOW - 3 * DAY)]
    late = say("add", "ben", "erin", NOW - 4 * DAY)
    yield "an admission that the state lists is done", \
        group(members=("dave",), applied=[late.tag]), [late]
    other = Statement("remove", A["carol"], late.id, late.time, late.arrived, A["dave"])
    yield "the id of another's statement does not make it done", group(applied=[late.tag]), [other]
    yield "a ban, and admissions against it", group(banned={"frank": "ben"}), [
        say("ban", "ben", "dave", t), say("add", "carol", "dave", t + 5),
        say("add", "carol", "frank", t + 5)]
    yield "an admin bans somebody and lets them in again without lifting the ban", group(), [
        say("ban", "ben", "dave", t), say("add", "ben", "dave", t + 5)]
    yield "a ban of somebody who was never in", group(), [say("ban", "ben", "frank", t)]
    yield "an admin lifts another admin's ban but not the owner's", \
        group(banned={"frank": "ben", "gina": "alice"}), [
            say("unban", "carol", "frank", t), say("unban", "carol", "gina", t)]
    yield "a ban lifted, and the person let in", group(banned={"frank": "ben"}), [
        say("unban", "carol", "frank", t), say("add", "carol", "frank", t + 1)]
    yield "a ban and its lifting by one admin: out, but not banned", group(), [
        say("ban", "ben", "dave", t), say("unban", "ben", "dave", t + 1)]
    yield "a late copy of an old lifting lifts nothing", group(banned={"frank": "ben"}), [
        say("unban", "carol", "frank", NOW - 4 * DAY), say("ban", "ben", "frank", NOW - 3 * DAY)]
    yield "the owner bans whom an admin has banned", group(banned={"frank": "ben"}), [
        say("ban", "alice", "frank", t)]
    yield "two ban one person: the first is named", group(), [
        say("ban", "carol", "dave", t + 1), say("ban", "ben", "dave", t)]
    yield "a follower does not know the bans", group("public", banned="closed"), [
        say("ban", "ben", "dave", t), say("unban", "carol", "frank", t),
        say("add", "carol", "frank", t)]
    yield "a follower who hears of no ban", group("public", banned="closed"), [
        say("remove", "ben", "dave", t)]
    yield "a statement from more than 28 days before the state", group(), [
        say("remove", "ben", "dave", NOW - DAY - LIFE - 1),
        say("remove", "ben", "erin", NOW - DAY - LIFE)]
    yield "a clock that is ahead of the state's", group(members=("dave",)), [
        say("remove", "ben", "erin", NOW + 600, arrived=NOW)]

    tight = {"add": 2, "removePercent": 0, "removeMin": 1}
    yield "over an admin's limits: the rest waits", group(limits=tight), [
        *(say("add", "ben", x, t + i) for i, x in enumerate(("frank", "gina", "henry"))),
        say("remove", "ben", "dave", t), say("ban", "ben", "erin", t + 1)]
    yield "the limits are for each admin and each day", group(limits=tight), [
        say("remove", "ben", "dave", t), say("remove", "carol", "erin", t),
        say("ban", "ben", "gina", t - DAY)]
    yield "earlier dates give no more room", group(limits=tight), [
        say("add", "ben", "frank", t, arrived=t), say("add", "ben", "gina", t, arrived=t + 1),
        say("add", "ben", "henry", t - 5 * DAY, arrived=t + 2)]
    old = NOW - DAY - LIFE - 1  # too old for a state of yesterday, and not for the one before it
    yield "what is too old by now has a place in the day on which it came", group(limits=tight), [
        say("add", "ben", "frank", old, arrived=t), say("add", "ben", "gina", old, arrived=t + 1),
        say("add", "ben", "henry", t + 2), say("remove", "ben", "dave", t + 3)]
    yield "and the same person has no second one", group(limits=tight), [
        say("add", "ben", "frank", old, arrived=t), say("add", "ben", "frank", t + 1),
        say("add", "ben", "gina", t + 2), say("add", "ben", "henry", t + 3)]
    both = ("dave", "erin", "frank", "gina")
    yield "what was taken in goes before what was not", group(members=both, limits=tight), [
        say("add", "ben", "henry", old, arrived=t), say("add", "ben", "frank", old, arrived=t + 1),
        say("add", "ben", "gina", old, arrived=t + 2), say("add", "ben", "henry", t + 3)]
    done = [say("add", "ben", x, t + i) for i, x in enumerate(("frank", "gina"))]
    yield "also when the owner has refused it since", group(members=both, limits=tight), [
        *done, say("add", "ben", "henry", t + 2)], {"refuse": [s.tag for s in done]}
    yield "but none in another day, and none of another admin's", group(limits=tight), [
        say("add", "ben", "frank", old, arrived=t - DAY),
        say("add", "ben", "gina", old, arrived=t - DAY), say("add", "carol", "gina", old, arrived=t),
        say("add", "carol", "erin", old, arrived=t), say("add", "ben", "henry", t)]
    yield "what the state has taken in keeps its place", group(limits=tight), [
        say("add", "ben", "frank", t, arrived=t),
        say("add", "ben", "dave", t - 100, arrived=t + 50),
        say("add", "ben", "erin", t - 99, arrived=t + 50)], {"published": t}
    yield "one person twice takes one place", group(limits=tight), [
        say("add", "ben", "frank", t), say("add", "ben", "frank", t + 1),
        say("add", "ben", "gina", t + 2)]
    yield "the owner has no limits", group(limits=tight), [
        say("remove", "alice", x, t) for x in ("dave", "erin", "carol")]
    yield "limits of nothing", group(limits={"add": 0, "removePercent": 0, "removeMin": 0}), [
        say("add", "ben", "frank", t), say("remove", "ben", "dave", t)]
    yield "a share of the members, rounded down", group(
        "public", members=("dave", "erin"), limits={"removePercent": 50, "removeMin": 1}), [
            say("remove", "ben", x, t + i) for i, x in enumerate(("dave", "erin", "frank"))]
    three = [say("add", "ben", x, t + i) for i, x in enumerate(("frank", "gina", "henry"))]
    waiting = group(limits=tight, held=[three[0].tag, three[2].tag])
    yield "what the state holds waits, also with room", waiting, three
    yield "the owner allows one and refuses the other", waiting, three, {
        "allow": {three[0].tag: NOW}, "refuse": [three[2].tag]}
    others = [say("unban", "ben", "gina", t), say("leave", "dave", "dave", t),
              say("add", "alice", "frank", t)]
    yield "only what an admin adds, removes or bans can wait", \
        group(banned={"gina": "carol"}, held=[s.tag for s in others]), others
    none = {"add": 50, "removePercent": 0, "removeMin": 0}
    yield "what waits is no longer needed", group(limits=none), [
        say("remove", "ben", "dave", t), say("remove", "alice", "dave", t + 9)]
    yield "what waits about somebody whom the owner makes an admin is refused", \
        group(limits=none), [say("ban", "ben", "dave", t)], {
            "draft": lambda draft: draft.admins.append(A["dave"])}
    early = say("add", "ben", "frank", t - DAY)
    yield "a statement that comes again is one statement, of the day it came first", \
        group(limits=tight), [early.again(t + 2), early, say("add", "ben", "gina", t),
                              say("add", "ben", "henry", t + 1)]
    twice = say("add", "ben", "frank", t)
    yield "one id for two things: both count, and it is listed once", group(), [
        twice, Statement("add", A["ben"], twice.id, twice.time, twice.arrived, A["gina"]),
        say("remove", "carol", "frank", t + 1), say("remove", "carol", "gina", t + 1)]

    # An author who uses one id twice, for two things at one time.
    def also(s, act, about):
        return Statement(act, s.author, s.id, s.time, s.arrived, A[about])

    one, two = say("remove", "ben", "frank", t), say("unban", "carol", "dave", t)
    yield "one id and one time for two opposite things: the later one is the later command", \
        group(banned={"gina": "ben"}), [one, also(one, "add", "frank"), two,
                                        also(two, "ban", "dave"), also(two, "ban", "gina"),
                                        also(two, "unban", "gina")]
    one = say("add", "ben", "frank", t)
    yield "one id and one time for three people, and room for two: the lower addresses", \
        group(limits=tight), [one, also(one, "add", "gina"), also(one, "add", "henry")]
    low, high = sorted(("dave", "erin"), key=A.get)
    one = say("ban", "ben", low, t)
    yield "one id and one time, room for one: the command decides before the address", \
        group(limits=tight), [one, also(one, "remove", high)]
    one = say("add", "ben", "frank", NOW - DAY - LIFE - 1)
    yield "one id at two times: two statements", group(), [
        one, Statement("add", one.author, one.id, t * 1000, t, one.address)]

    def at_once(first, second, time=t):
        """Two statements at one time, the second of which has the higher tag."""
        while True:
            one, two = say(*first, time), say(*second, time)
            if one.tag < two.tag:
                return one, two

    yield "at one time the higher tag is the later one, whatever the two ask", group(), [
        *at_once(("remove", "ben", "frank"), ("add", "ben", "frank")),
        *at_once(("add", "carol", "gina"), ("remove", "carol", "gina"))]
    while True:
        old = say("remove", "carol", "frank", NOW - 2 * DAY)
        one = Statement("add", A["ben"], old.id, old.time, old.arrived, old.address)
        if old.tag < one.tag:
            break
    yield "one id and one time of two authors: the tags differ, and decide", \
        group(applied=[old.tag]), [old, one]
    yield "one a day: of two that arrive together the earlier one", group(limits={"add": 1}), [
        say("add", "ben", "frank", t + 1, arrived=t + 9),
        say("add", "ben", "gina", t, arrived=t + 9)]
    held = [say("add", "ben", x, t + i) for i, x in enumerate(("frank", "gina", "henry"))]
    holding = group(limits={"add": 1}, held=[held[0].tag])
    yield "one a day: what the state holds takes no place", holding, held
    yield "one a day: what the owner allows takes a place", holding, held, {
        "allow": {held[0].tag: NOW}}
    yield "one a day: the owner allows one more", holding, held, {"allow": {held[2].tag: NOW}}
    one = say("add", "ben", "frank", t)
    same = Statement("add", one.author, one.id, one.time + 60000, one.arrived + 60, A["gina"])
    yield "what the owner allows is what had come by then, not what comes later with its id", \
        group(limits={"add": 0}), [one, same], {"allow": {one.tag: t + 59}}
    yield "and what comes in the same second had come by then", group(limits={"add": 0}), [
        one, same], {"allow": {one.tag: t + 60}}
    yield "the same where the state holds the id", group(held=[one.tag]), [one, same], {
        "allow": {one.tag: t + 59}}
    yield "a later copy of what the owner has allowed is no other statement", \
        group(limits={"add": 0}), [one.again(t + 90), one], {"allow": {one.tag: t}}

    old = say("remove", "alice", "frank", NOW - 2 * DAY)
    yield "an admission from before a removal that is done has no say, in nothing", \
        group(applied=[old.tag]), [say("add", "ben", "frank", NOW - 3 * DAY), old,
                                   say("add", "carol", "frank", t)]
    yield "after a removal that only counts, the earlier admission still says who and when", \
        group(), [say("add", "ben", "frank", NOW - 3 * DAY), say("remove", "carol", "frank", t),
                  say("add", "carol", "frank", t + 1)]
    yield "somebody leaves between two admissions", group(), [
        say("add", "ben", "frank", t), say("leave", "frank", "frank", t + 1),
        say("add", "carol", "frank", t + 2)]
    taken_in = say("add", "ben", "erin", NOW - 3 * DAY)
    yield "a leave that comes late, from before the admission that the state has taken in", \
        group(applied=[taken_in.tag]), [
            say("add", "ben", "dave", NOW - 3 * DAY), taken_in,
            say("leave", "dave", "dave", NOW - 4 * DAY, arrived=NOW),
            say("leave", "erin", "erin", NOW - 4 * DAY, arrived=NOW)]
    yield "a leave that comes late, from after the admission that the state has taken in", \
        group(applied=[taken_in.tag]), [
            say("add", "ben", "dave", NOW - 3 * DAY), taken_in,
            say("leave", "dave", "dave", NOW - 2 * DAY, arrived=NOW),
            say("leave", "erin", "erin", NOW - 2 * DAY, arrived=NOW)]
    yield "a late leave, and an admission by one who has said since that the person goes", \
        group(applied=[taken_in.tag]), [
            taken_in, say("remove", "ben", "erin", NOW - 3 * DAY + 60),
            say("leave", "erin", "erin", NOW - 4 * DAY, arrived=NOW)]
    yield "only an admission by the owner or an admin makes a leave heard", group(), [
        say("add", "dave", "frank", t), say("leave", "frank", "frank", t + 1),
        say("add", "ben", "gina", t), say("leave", "gina", "gina", t + 1)]
    done = [say("leave", "frank", "frank", NOW - 2 * DAY),
            say("ban", "carol", "gina", NOW - 2 * DAY),
            say("remove", "carol", "henry", NOW - 4 * DAY),
            say("remove", "carol", "henry", NOW - 2 * DAY)]
    yield "every leave, ban and removal that is done takes the say of older admissions", \
        group(applied=[s.tag for s in done]), [
            *done, *(say("add", "ben", x, NOW - 3 * DAY) for x in ("frank", "gina", "henry"))]
    old = say("ban", "alice", "gina", NOW - 3 * DAY)
    yield "a ban of the owner that is done does not make an admin's ban the owner's", \
        group(applied=[old.tag]), [old, say("ban", "ben", "gina", t)]
    old = say("unban", "alice", "gina", NOW - 3 * DAY)
    yield "a lifting that is done lifts nothing", \
        group(banned={"gina": "alice"}, applied=[old.tag]), [old, say("add", "ben", "gina", t)]
    yield "a follower hears of a ban and of its lifting by the same admin", \
        group("public", banned="closed"), [say("ban", "ben", "frank", t),
                                           say("unban", "ben", "frank", t + 1)]
    yield "a follower hears late of the ban of a member, and of that of a stranger", \
        group("public", banned="closed"), [say("ban", "ben", "dave", t),
                                           say("ban", "ben", "frank", t)], {"published": t}
    last, refused = say("add", "ben", "frank", t), say("add", "alice", "ben", t + 3)
    yield "the owner puts an admin out: nobody else's word saves them, and nothing waits", \
        group(held=[last.tag]), [last, say("remove", "alice", "ben", t + 1),
                                 say("add", "carol", "ben", t + 2), refused], {
            "refuse": [refused.tag]}
    yield "an admin whom the owner puts out can still leave, and the owner's own words stay", \
        group(), [say("remove", "alice", "ben", t), say("leave", "ben", "ben", t + 1),
                  say("add", "alice", "frank", t + 2)]
    shown = say("add", "ben", "dave", t)
    yield "what the state shows is done, also when it holds it", \
        group(held=[shown.tag]), [shown], {"published": t}
    yield "the owner puts back somebody who was out and said that they leave", \
        group(members=("dave",)), [say("leave", "erin", "erin", t),
                                   say("leave", "frank", "frank", t)], {
            "draft": lambda draft: draft.members.__setitem__(A["erin"], (100, A["alice"]))}

    def dismiss_and_undo(draft):
        draft.admins = [A["carol"]]
        draft.members[A["dave"]] = (100, A["alice"])
        del draft.members[A["frank"]]

    yield "the owner dismisses an admin and undoes what they did", group(), [
        say("add", "ben", "frank", t), say("remove", "ben", "dave", t)], {"draft": dismiss_and_undo}
    yield "what somebody said before they became an admin stays without effect", \
        group(admins=("carol",), members=("ben", "dave")), [say("remove", "ben", "dave", t)], {
            "draft": lambda draft: draft.admins.append(A["ben"])}
    yield "the owner puts back somebody who was removed", group(), [
        say("remove", "ben", "dave", t)], {
            "draft": lambda draft: draft.members.__setitem__(A["dave"], (100, A["alice"]))}
    yield "another kind takes another number", group(admins=()), [], {
        "draft": lambda draft: setattr(draft, "kind", "public")}
    yield "a hidden history: every admission takes another number", group(history=False), [
        say("add", "ben", "frank", t)]
    yield "in a public group the number stays", group("public"), [say("remove", "ben", "dave", t)]
    yield "a state is due for what it has to list, also when nobody comes or goes", \
        group(members=("dave",)), [say("remove", "ben", "erin", t),
                                   say("add", "carol", "erin", t + 1)]
    yield "tags of statements that nobody knows any more stay", \
        group(applied=[b"unknown1"], held=[b"unknown2"]), [say("remove", "ben", "dave", t)]
    yield "the owner's orders are always listed", group(applied=[b"unknown1", b"an order"]), [
        say("ban", "alice", "dave", t + 5), say("remove", "ben", "alice", t)], {
            "orders": [(t * 1000, b"an order"), ((t + 9) * 1000, b"order  2"),
                       ((NOW - LIFE - 1) * 1000, b"order  3")]}
    ages = [say("remove", "ben", "dave", NOW - LIFE), say("remove", "ben", "dave", NOW - LIFE - .1)]
    yield "28 days to the second: the older ones are not listed any more, and nothing twice", \
        group(applied=[b"unknown1", b"unknown1", b"order  5", *(s.tag for s in ages)]), ages, {
            "orders": [((NOW - LIFE) * 1000, b"order  4"), ((NOW - LIFE) * 1000 - 1, b"order  5")]}
    yield "what the new list shows is listed when its time is after now, to the second", group(), [
        say("add", "ben", "frank", NOW + .9, arrived=NOW),
        say("add", "ben", "gina", NOW + 1, arrived=NOW)]
    yield "another day of joining is a reason for a new state", group(), [], {
        "draft": lambda draft: draft.members.__setitem__(A["dave"], (101, A["alice"]))}
    yield "and so is another who let somebody in", group(), [], {
        "draft": lambda draft: draft.members.__setitem__(A["dave"], (100, A["ben"]))}
    # Who has the key and is in no state.
    yield "who was let in and put out before any state had them may have the key: another number", \
        group(), [say("add", "ben", "frank", t), say("remove", "carol", "frank", t + 1)]
    yield "the same for one who leaves again", group(), [
        say("add", "ben", "frank", t), say("leave", "frank", "frank", t + 1)]
    late = say("remove", "carol", "frank", t + 1)
    yield "and when the state knew of the removal before the `add` came", \
        group(applied=[late.tag]), [late, say("add", "ben", "frank", t)]
    refused = say("add", "ben", "frank", t)
    yield "and when the owner refuses the `add`: its author may not have known that it waits", \
        group(limits={"add": 0}), [refused], {"refuse": [refused.tag]}
    yield "an `add` that waits is not decided yet", group(limits={"add": 0}), [
        say("add", "ben", "frank", t)]
    yield "a hidden history is no difference: it may have been open when they came", \
        group(history=False), [say("add", "ben", "frank", t), say("remove", "carol", "frank", t + 1)]
    yield "and in a public group there is none", group("public"), [
        say("add", "ben", "frank", t), say("remove", "carol", "frank", t + 1)]


def random_cases(teller, count):
    dice = Dice(b"rules")
    people = list(teller.address)
    today = NOW // DAY
    cases = []
    for i in range(count):
        kind = dice.pick(("private", "public"))
        inside = ["alice"] + [p for p in people[1:] if dice.chance(60)]
        admins = [p for p in inside[1:] if dice.chance(35)][:3]
        bosses, outside = ["alice", *admins], [p for p in people if p not in inside]
        A = teller.address
        state = Group(kind, A["alice"], [A[a] for a in admins],
                      {A[m]: (today - 40 + dice.below(30), A[dice.pick(bosses)]) for m in inside},
                      None if kind == "public" and dice.chance(30) else
                      {A[x]: A[dice.pick(bosses)] for x in outside if dice.chance(30)},
                      {**LIMITS, "admin": {"add": dice.below(4), "removeMin": dice.below(4),
                                           "removePercent": dice.pick((0, 25, 100))}},
                      history=dice.chance(70))
        published = NOW - dice.pick((600, DAY, 5 * DAY, 20 * DAY))
        statements = []
        for _ in range(1 + dice.below(8)):
            act = dice.pick(("add", "add", "remove", "remove", "ban", "unban", "leave"))
            author = dice.pick(people if dice.chance(15) else bosses + admins)
            about = dice.pick(people[-6:] + admins)
            if act == "leave":
                author = about = dice.pick(people)
            made = published + (dice.below(7) - 3) * 7000 - (LIFE if dice.chance(15) else 0)
            time = min(made, NOW + 1000)
            arrived = min(max(time, published - dice.below(3 * DAY)), NOW)
            statements.append(teller.say(act, author, about, time + dice.below(3), arrived))
            if dice.chance(10):  # one id for two things
                s = statements[-1]
                statements.append(Statement(dice.pick(ACTS[:4]), s.author, s.id, s.time, s.arrived,
                                            A[dice.pick(people[-6:])]))
        tags = [s.tag for s in statements]
        if dice.chance(25):
            copy = dice.pick(statements)
            statements.append(copy.again(min(copy.arrived + dice.below(2 * DAY), NOW)))
        state.applied = [t for t in tags if dice.chance(15)]
        state.held = [t for t in tags if t not in state.applied and dice.chance(10)]
        allow = {s.tag: dice.pick((NOW, s.arrived, s.arrived - 1)) for s in statements
                 if s.tag not in state.applied and dice.chance(10)}
        refuse = [t for t in tags if t not in state.applied and t not in allow and dice.chance(10)]
        cases.append(teller.case(f"at random, {i + 1}", state, statements, published, allow=allow,
                                 refuse=refuse))
    return cases


def chan_cases(names):
    small = {"chat": {"hour": 2, "day": 4, "first": 3, "bytes": 10},
             "post": {"hour": 1, "day": 2, "first": 1, "bytes": 20},
             "admin": LIMITS["admin"], "keyChanges": 6}
    today, hour = NOW // DAY, NOW // HOUR * HOUR

    def case(about, messages, **changes):
        group = {"kind": "private", "owner": "alice", "admins": ["ben"],
                 "members": {"alice": 100, "ben": today, "carol": today - 6, "dave": today - 7},
                 "banned": {}, "former": {}, "limits": small, "closed": False, "requests": True,
                 "boss": True, "published": NOW - DAY, "left": None, "coordinator": "coordinator",
                 "chan": "chan", "toCoordinator": False, **changes}
        group.setdefault("stateAdmins", group["admins"])
        rows, taken = [], {}
        for cmd, sender, sent, expires, arrived, size in messages:
            counts = taken.setdefault(sender, {})
            result = judge(group, cmd, sender, sent, expires, arrived, size, counts)
            if result == "take" and cmd in ("chat", "post"):
                placed = placed_at(cmd, sent, expires, arrived)
                for key in ((cmd, "hour", placed // HOUR), (cmd, "day", placed // DAY)):
                    counts[key] = counts.get(key, 0) + 1
            rows.append([cmd, sender, sent, expires, arrived, size, result])
        shown = {k: v for k, v in group.items() if k not in ("chan", "coordinator")
                 and (k != "toCoordinator" or v)}
        return {"about": about, **shown, "messages": rows}

    def m(cmd, sender, sent=NOW, expires=None, arrived=None, size=5):
        """A message sent at a second, which arrives at once and lives as long as its kind does."""
        return cmd, sender, sent * 1000 + 7, sent + life_of(cmd) if expires is None else expires, \
            sent if arrived is None else arrived, size

    cases = [
        case("an hour has room for two", [m("chat", "dave", hour + 60 * i) for i in range(4)]
             + [m("chat", "dave", hour + HOUR), m("chat", "alice", hour), m("post", "dave", hour)]),
        case("a day has room for four", [m("chat", "dave", hour - HOUR * i) for i in range(6)]),
        case("the first week, which is over for dave", [
            m("chat", x, hour - HOUR * i) for x in ("carol", "dave", "ben") for i in range(5)]),
        case("size", [m("chat", "dave", size=10), m("chat", "dave", size=11),
                      m("post", "dave", size=20), m("post", "dave", size=21)]),
        case("false times: never later than the arrival, never earlier than the life allows", [
            m("chat", "dave", NOW + 5 * DAY, NOW + WEEK, NOW),
            m("chat", "dave", NOW + 5 * DAY, NOW + WEEK, NOW),
            m("chat", "dave", NOW, NOW + WEEK, NOW),
            m("chat", "dave", NOW - 90 * DAY, NOW + WEEK - 3 * DAY, NOW),
            m("chat", "dave", NOW - 80 * DAY, NOW + WEEK - 3 * DAY, NOW),
            m("chat", "dave", NOW - 3 * DAY, NOW + WEEK - 3 * DAY, NOW)]),
        case("a computer that was off counts like one that was on", [
            m("chat", "dave", NOW - DAY * i, arrived=NOW) for i in range(5) for _ in range(3)]),
        case("limits of nothing", [m("chat", "alice"), m("post", "alice")], limits={
            **small, "chat": {"hour": 0, "day": 4, "first": 3, "bytes": 10},
            "post": {"hour": 1, "day": 0, "first": 1, "bytes": 20}}),
        case("strangers, the chan itself, and one who is out", [
            m("chat", "erin"), m("chat", "chan"), m("post", "chan"),
            m("chat", "frank", NOW - HOUR - 1), m("chat", "frank", NOW - HOUR), m("post", "frank"),
            m("chat", "frank", NOW - 9 * DAY, NOW + WEEK, NOW)],
             former={"frank": NOW - HOUR}),
        case("a chan the group has left", [
            m("chat", "dave", expires=NOW - DAY + 14 * DAY),
            m("chat", "dave", expires=NOW - DAY + 14 * DAY + 1),
            m("post", "dave", expires=NOW - DAY + 35 * DAY),
            m("post", "dave", expires=NOW - DAY + 35 * DAY + 1),
            m("remove", "ben", expires=NOW - DAY + 35 * DAY),
            m("remove", "ben", expires=NOW - DAY + 35 * DAY + 1),
            m("asks", "alice", expires=NOW - DAY + 14 * DAY + 1)], left=NOW - DAY),
        case("a closed group", [
            m("chat", "dave", NOW - DAY, arrived=NOW),
            m("chat", "dave", NOW - DAY + 1, arrived=NOW),
            m("post", "alice"), m("remove", "ben", NOW - DAY, arrived=NOW), m("remove", "ben"),
            m("asks", "alice", NOW - 2 * DAY)], closed=True),
        case("statements", [
            m("add", "alice"), m("remove", "ben"), m("ban", "ben"), m("unban", "alice"),
            m("hide", "ben"), m("unhide", "alice"), m("remove", "dave"), m("hide", "erin"),
            m("ban", "coordinator"), m("add", "ben", NOW + GRACE, NOW + LIFE, NOW),
            m("add", "ben", NOW + GRACE + 1, NOW + LIFE, NOW),
            m("add", "ben", NOW - 20 * DAY, NOW + LIFE, NOW)]),
        case("leaving a private group", [m("leave", x) for x in ("dave", "frank", "erin")],
             former={"frank": NOW - HOUR}),
        case("a leave from before the group became public", [
            m("leave", x) for x in ("dave", "frank", "erin")],
             kind="public", former={"frank": NOW - HOUR}, left=NOW - HOUR),
        case("what an admin said is heard also when they have left meanwhile, but no hide", [
            m(cmd, x) for x in ("ben", "carol")
            for cmd in ("add", "remove", "ban", "unban", "hide", "unhide")],
             stateAdmins=["ben", "carol"], former={"carol": NOW - HOUR},
             members={"alice": 100, "ben": today}),
        case("a member who is no admin may only leave", [
            m(cmd, x) for x in ("dave", "erin")
            for cmd in ("add", "remove", "ban", "unban", "hide", "unhide")]),
        case("a public group is no different for statements, for former members and for sizes", [
            m("add", "ben"), m("unhide", "alice"), m("add", "dave"), m("unban", "erin"),
            m("chat", "frank", NOW - HOUR - 1), m("post", "frank", NOW - HOUR - 1),
            m("chat", "frank", NOW - HOUR), m("post", "frank", NOW - HOUR),
            m("chat", "dave", size=11), m("post", "dave", size=21)],
             kind="public", former={"frank": NOW - HOUR}),
        case("the chan itself on the list, even as an admin", [
            m(cmd, "chan") for cmd in ("chat", "post", "add", "remove", "leave", "hide")],
             admins=["ben", "chan"], stateAdmins=["ben", "chan"],
             members={"alice": 100, "ben": today, "chan": 100}),
        case("a former member's message goes by its moment, not by its arrival", [
            m("chat", "frank", NOW - 2 * HOUR, arrived=NOW)], former={"frank": NOW - HOUR}),
        case("a closed group takes no request, also none from before", [
            m("request", "erin", NOW - 2 * DAY, arrived=NOW)], kind="public", closed=True),
        case("nothing that was said after the closing is taken", [
            m(cmd, x, at, arrived=NOW) for at in (NOW - DAY, NOW - DAY + 1) for cmd, x in (
                ("add", "alice"), ("ban", "alice"), ("unban", "alice"), ("hide", "alice"),
                ("unhide", "alice"), ("post", "dave"), ("chat", "carol"))],
             kind="public", closed=True),
        case("the first week holds for posts too", [
            m("post", x, hour - HOUR * i) for x in ("carol", "dave", "ben") for i in range(3)]),
        case("the first week does not hold for the owner", [
            m("chat", "alice", hour - HOUR * i) for i in range(5)],
             members={"alice": today, "ben": today}),
        case("a moment before the day of joining belongs to the first week", [
            m("chat", "dave", hour - HOUR * i) for i in range(4)],
             members={"alice": 100, "ben": 100, "dave": today + 30}),
        case("the first week goes by the moment, not by the arrival", [
            m("chat", "carol", hour - HOUR * i, arrived=NOW + 2 * DAY) for i in range(4)]),
        case("the limit of the first week counts only where it is the lower one", [
            m("chat", "carol", hour - HOUR * i) for i in range(4)], limits={
            **small, "chat": {"hour": 2, "day": 2, "first": 3, "bytes": 10}}),
        case("requests passed on", [m("asks", x) for x in ("alice", "coordinator", "ben")]),
        case("a request that was made before requests were turned off is still passed on", [
            m("asks", "alice")], requests=False, members={"alice": today, "ben": today}),
        case("nothing is passed on in a public group", [m("asks", "alice")], kind="public"),
        case("requests in a public group", [
            m("request", "erin"), m("request", "dave"), m("request", "gina"),
            m("request", "erin", expires=NOW + WEEK + GRACE),
            m("request", "erin", expires=NOW + WEEK + GRACE + 1)],
             kind="public", banned={"gina": "ben"}),
        case("an admin who cannot open the box yet does not know who is banned", [
            m("request", "gina")], kind="public", banned=None),
        case("requests are for the owner and the admins", [m("request", "erin")], kind="public",
             boss=False, banned=None),
        case("requests are off", [m("request", "erin")], kind="public", requests=False),
        case("requests to a private group go to the coordinator", [m("request", "erin")]),
        case("the coordinator of a private group takes requests", [
            m("request", "erin"), m("request", "dave"), m("request", "gina"),
            m("request", "erin", expires=NOW + WEEK + GRACE),
            m("request", "erin", expires=NOW + WEEK + GRACE + 1)],
             banned={"gina": "ben"}, toCoordinator=True),
        case("the coordinator of a public group takes none", [m("request", "erin")], kind="public",
             toCoordinator=True),
        case("the coordinator takes none when requests are off", [m("request", "erin")],
             requests=False, toCoordinator=True),
        case("a closed group takes none by its coordinator either", [
            m("request", "erin", NOW - 2 * DAY, arrived=NOW)], closed=True, toCoordinator=True),
        *(case(f"who leaves a {kind} group tells the coordinator", [
            m("leave", x) for x in ("dave", "frank", "erin")], kind=kind,
            former={"frank": NOW - DAY}, toCoordinator=True) for kind in ("private", "public")),
        case("what goes from one person to another has no place in a chan", [
            m(cmd, "alice") for cmd in ("accept", "key", "owner", "state", "order")]),
    ]
    dice = Dice(b"chans")
    inside = ("alice", "ben", "carol", "dave")
    for i in range(20):
        messages = []
        for _ in range(16):
            cmd = dice.pick(("chat", "chat", "chat", "post", "post", "remove", "asks", "request"))
            arrived = NOW - dice.below(3 * HOUR)
            sent = arrived - dice.pick((0, 0, 0, -HOUR, HOUR, DAY, 6 * DAY, 40 * DAY))
            sent -= dice.below(900)
            expires = arrived + life_of(cmd) - dice.pick((0, 0, 0, DAY, 5 * DAY, -2 * HOUR))
            sender = dice.pick(inside if dice.chance(75) else ("erin", "frank", "chan"))
            messages.append(m(cmd, sender, sent, expires, arrived, 1 + dice.below(22)))
        numbers = [dice.below(5) for _ in range(6)]
        cases.append(case(
            f"at random, {i + 1}", messages, kind=dice.pick(("private", "public")),
            former={"frank": NOW - dice.below(2 * DAY)}, boss=dice.chance(50),
            closed=dice.chance(15), requests=dice.chance(80),
            left=NOW - dice.below(12 * DAY) if dice.chance(30) else None,
            limits={**small, "chat": {"hour": 1 + numbers[0], "day": 2 + numbers[1],
                                      "first": numbers[2], "bytes": 16},
                    "post": {"hour": numbers[3], "day": 1 + numbers[4], "first": numbers[5],
                             "bytes": 20}}))
    # Everybody says everything, in groups of all kinds.
    dice, others = Dice(b"chans, all commands"), ("ben", "carol", "dave", "erin", "frank", "gina")
    commands = ("chat", "chat", "chat", "post", "post", "add", "remove", "ban", "unban", "leave",
                "hide", "unhide", "asks", "request", "request")
    for i in range(80):
        members = {"alice": today - 40, **{x: today - dice.pick((40, 8, 7, 6, 5, 1, 0, 0, -1))
                                           for x in others[:5] if dice.chance(60)}}
        outside = [x for x in others if x not in members]
        numbers = [dice.below(6) for _ in range(6)]
        group = {
            "kind": dice.pick(("private", "public")), "members": members,
            "admins": [x for x in members if x != "alice" and dice.chance(35)],
            "former": {x: NOW - dice.pick((0, 1, HOUR, DAY)) for x in outside if dice.chance(50)},
            "stateAdmins": [],
            "banned": None if dice.chance(15) else {x: "alice" for x in outside if dice.chance(30)},
            "limits": {**small, "chat": {"hour": numbers[0], "day": numbers[1],
                                         "first": numbers[2], "bytes": 16},
                       "post": {"hour": numbers[3], "day": numbers[4], "first": numbers[5],
                                "bytes": 20}},
            "closed": dice.chance(20), "requests": dice.chance(70), "boss": dice.chance(70),
            "published": NOW - dice.pick((0, HOUR, DAY)),
            "left": NOW - dice.below(16 * DAY) if dice.chance(35) else None}
        group["stateAdmins"] = group["admins"] + [x for x in group["former"] if dice.chance(35)]
        messages = []
        for _ in range(20):
            cmd = dice.pick(commands)
            sender = dice.pick(("alice", *others, "chan", "coordinator") if dice.chance(50)
                               else tuple(members))
            life, arrived = life_of(cmd), NOW - dice.pick((0, 0, 1, HOUR, DAY, 2 * DAY))
            sent = dice.pick((arrived, arrived, group["published"],
                              group["former"].get(sender, arrived)))
            sent += dice.pick((0, 0, 0, -1, 1, -HOUR, HOUR, GRACE, GRACE + 1, -DAY, -6 * DAY))
            until = (group["left"] or arrived) + life + WEEK
            expires = dice.pick((sent + life, arrived + life, until, until + 1,
                                 arrived + life - dice.below(3 * DAY),
                                 sent + life - GRACE, sent + life - GRACE - 1,
                                 arrived + WEEK + GRACE, arrived + WEEK + GRACE + 1))
            size = dice.pick((0, 1, 15, 16, 17, 20, 21))
            messages.append(m(cmd, sender, sent, expires, arrived, size))
        cases.append(case(f"everybody says everything, {i + 1}", messages, **group))
    dice = Dice(b"chans, to the coordinator")
    for i in range(20):
        members = {"alice": today - 40, **{x: today for x in others if dice.chance(40)}}
        outside, published = [x for x in others if x not in members], NOW - dice.below(2 * DAY)
        messages = []
        for _ in range(12):
            cmd, arrived = dice.pick(("leave", "request")), NOW - dice.pick((0, 1, HOUR, DAY))
            sent = dice.pick((arrived, arrived, published)) + dice.pick((0, 0, -1, 1, -HOUR))
            expires = dice.pick((sent, arrived)) + life_of(cmd) + dice.pick(
                (0, 0, -DAY, GRACE, GRACE + 1, -GRACE, -GRACE - 1))
            messages.append(m(cmd, dice.pick(("alice", *others)), sent, expires, arrived))
        cases.append(case(
            f"sent to the coordinator, {i + 1}", messages, kind=dice.pick(("private", "public")),
            members=members, admins=[x for x in members if x != "alice" and dice.chance(35)],
            former={x: NOW - DAY for x in outside if dice.chance(50)},
            banned={x: "alice" for x in outside if dice.chance(30)}, published=published,
            closed=dice.chance(20), requests=dice.chance(80), toCoordinator=True))
    return cases


# ---- The Unicode tables of a title -------------------------------------------------------------


def unicode_digest(folder):
    """SHA-256 over T of "x" + c + "x" and a line feed, for every character c a title may hold."""
    fold, excluded, category, order, parts, ranges = {}, set(), {}, {}, {}, []
    with open(pathlib.Path(folder) / "DerivedNormalizationProps.txt", encoding="utf-8") as file:
        for line in file:
            fields = [f.strip() for f in line.split("#")[0].split(";")]
            if len(fields) < 2:
                continue
            first, _, last = fields[0].partition("..")
            span = range(int(first, 16), int(last or first, 16) + 1)
            if fields[1] == "NFKC_CF":
                fold.update({c: [int(x, 16) for x in fields[2].split()] for c in span})
            elif fields[1] == "Full_Composition_Exclusion":
                excluded.update(span)
    first = 0
    with open(pathlib.Path(folder) / "UnicodeData.txt", encoding="utf-8") as file:
        for line in file:
            fields = line.split(";")
            c = int(fields[0], 16)
            if fields[1].endswith(", First>"):
                first = c
            elif fields[1].endswith(", Last>"):
                ranges.append((first, c, fields[2]))
            else:
                category[c], order[c] = fields[2], int(fields[3])
                if fields[5] and fields[5][0] != "<":
                    parts[c] = [int(x, 16) for x in fields[5].split()]
    pairs = {tuple(v): c for c, v in parts.items() if len(v) == 2 and c not in excluded}

    def apart(c):
        if 0xAC00 <= c <= 0xD7A3:
            c -= 0xAC00
            tail = [0x11A7 + c % 28] if c % 28 else []
            return [0x1100 + c // 588, 0x1161 + c % 588 // 28, *tail]
        return [y for x in parts[c] for y in apart(x)] if c in parts else [c]

    def together(a, b):
        if 0x1100 <= a <= 0x1112 and 0x1161 <= b <= 0x1175:
            return 0xAC00 + ((a - 0x1100) * 21 + b - 0x1161) * 28
        if 0xAC00 <= a <= 0xD7A3 and (a - 0xAC00) % 28 == 0 and 0x11A8 <= b <= 0x11C2:
            return a + b - 0x11A7
        return pairs.get((a, b))

    def form(text):
        marks = []
        for c in (y for x in text for y in fold.get(x, [x])):
            for x in apart(c):
                at = len(marks)
                while order.get(x) and at and order.get(marks[at - 1], 0) > order[x]:
                    at -= 1
                marks.insert(at, x)
        out, starter, last = [], None, 0
        for c in marks:
            own = order.get(c, 0)
            if starter is not None and (last < own or last == 0 and starter == len(out) - 1):
                one = together(out[starter], c)
                if one:
                    out[starter] = one
                    continue
            if own == 0:
                starter = len(out)
            last = own
            out.append(c)
        return one_spaced("".join(map(chr, out)))

    def kind(c):
        return category.get(c) or next((k for a, b, k in ranges if a <= c <= b), "Cn")

    digest = hashlib.sha256()
    for c in range(0x110000):
        if kind(c) not in REFUSED:
            digest.update(form([0x78, c, 0x78]).encode() + b"\n")
    return digest.hexdigest()


# ---- The files ---------------------------------------------------------------------------------


def pretty(value):
    """JSON with a line for each entry of the lists at the top."""
    lines = []
    for key, member in value.items():
        if isinstance(member, list):
            entries = ",\n  ".join(compact(e) for e in member)
            lines.append(f" {compact(key)}: [\n  {entries}\n ]")
        else:
            lines.append(f" {compact(key)}: {compact(member)}")
    return "{\n" + ",\n".join(lines) + "\n}\n"


def main(arguments):
    if arguments[:1] == ["--unicode"] and len(arguments) == 2:
        print(unicode_digest(arguments[1]))
        return 0
    if arguments not in ([], ["--check"]):
        print(__doc__, file=sys.stderr)
        return 2
    try:
        hashlib.new("ripemd160")
    except ValueError:
        print("this Python has no RIPEMD-160", file=sys.stderr)
        return 77  # which ctest takes for "skipped"
    files = {FORMAT: pretty(format_vectors()), RULES: pretty(rule_vectors())}
    wrong = 0
    for path, text in files.items():
        if not arguments:
            path.write_text(text, encoding="utf-8", newline="\n")
        elif path.read_text(encoding="utf-8") != text:
            print(f"{path} is not what this script makes", file=sys.stderr)
            wrong += 1
    if not wrong:
        print("PASS: the test vectors of groups are what tests/group_vectors.py makes")
    return 1 if wrong else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
