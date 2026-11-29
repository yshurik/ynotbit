"""A node behind a SOCKS5 proxy (Tor) finds its first peer: it asks the proxy for a bootstrap host by name,
so the name is never looked up here, learns an address from that peer and dials it through the proxy too.
Everything goes to a fake proxy on loopback; no public peer or resolver is contacted."""
import hashlib
import json
import os
import pathlib
import socket
import struct
import subprocess
import sys
import tempfile
import time

BOOTSTRAP = {("bootstrap8444.bitmessage.org", 8444), ("bootstrap8080.bitmessage.org", 8080)}


def frame(command, payload=b""):
    checksum = hashlib.sha512(payload).digest()[:4]
    return b"\xe9\xbe\xb4\xd9" + command.encode().ljust(12, b"\0") + struct.pack(">I", len(payload)) + checksum + payload


def read(sock, n):
    data = b""
    while len(data) < n:
        part = sock.recv(n - len(data))
        if not part:
            raise RuntimeError("the node closed the connection")
        data += part
    return data


def receive(sock):
    header = read(sock, 24)
    return header[4:16].rstrip(b"\0"), read(sock, struct.unpack(">I", header[16:20])[0])


def request(proxy):
    """The next connection to the proxy: its greeting answered, and what it asks to reach."""
    client, _ = proxy.accept()
    client.settimeout(8)
    assert read(client, 3) == b"\x05\x01\x00", "a SOCKS5 greeting offering no authentication"
    client.sendall(b"\x05\x00")
    version, command, reserved, kind = read(client, 4)
    assert (version, command, reserved) == (5, 1, 0), "a connect request"
    if kind == 3:
        host = read(client, read(client, 1)[0]).decode()
    else:
        assert kind == 1, ("an IPv4 address or a name", kind)
        host = socket.inet_ntoa(read(client, 4))
    port = struct.unpack(">H", read(client, 2))[0]
    return client, kind, host, port


def node(root, proxy_port, *extra):
    arguments = [sys.argv[1], os.environ.get("YNOTBIT_TEST_NODE_FLAG", "--node"), "-D", str(root),
                 "-r", f"127.0.0.1:{proxy_port}", "-B", "-i", "-L", "-R", "64", "-A", "1", *extra]
    return subprocess.Popen(arguments, stdout=subprocess.PIPE, stderr=subprocess.PIPE)


def stop(process):
    process.terminate()
    try:
        return process.communicate(timeout=5)
    except subprocess.TimeoutExpired:
        process.kill()
        return process.communicate()


def peers(root):
    for _ in range(200):
        try:
            return json.loads((root / "peers.json").read_text())
        except (FileNotFoundError, PermissionError):
            time.sleep(.01)
    return []


def check(process, test):
    try:
        test()
    except BaseException:
        out, err = stop(process)
        print(out.decode(errors="replace"), err.decode(errors="replace"), file=sys.stderr)
        raise
    stop(process)


with tempfile.TemporaryDirectory() as temporary:
    proxy = socket.socket()
    proxy.bind(("127.0.0.1", 0))
    proxy.listen(8)
    proxy.settimeout(8)
    proxy_port = proxy.getsockname()[1]

    root = pathlib.Path(temporary) / "first-run"
    process = node(root, proxy_port)

    def bootstrapped():
        client, kind, host, port = request(proxy)
        assert kind == 3 and (host, port) in BOOTSTRAP, ("asks for a bootstrap host by name", kind, host, port)
        client.sendall(b"\x05\x00\x00\x01\0\0\0\0\0\0")
        command, _ = receive(client)
        assert command == b"version", command
        address = struct.pack(">Q", 1) + b"\0" * 10 + b"\xff\xff\x7f\0\0\x01" + struct.pack(">H", port)
        agent = b"/proxy-test:/"
        version = struct.pack(">IQQ", 3, 1, int(time.time())) + address + address + struct.pack(">Q", 654321) \
            + bytes([len(agent)]) + agent + b"\x01\x01"
        client.sendall(frame("verack") + frame("version", version))
        while receive(client)[0] != b"getaddr":
            pass
        listed = []
        deadline = time.monotonic() + 8
        while not listed and time.monotonic() < deadline:
            listed = peers(root)
            time.sleep(.05)
        assert len(listed) == 1, listed
        entry = listed[0]
        assert entry.pop("seconds") >= 0, entry
        assert entry == {"address": f"{host}:{port}", "agent": "/proxy-test:/", "objects": 0, "outgoing": True,
                         "tls": False}, entry
        # An address the bootstrap host gives is dialed through the proxy, by address.
        gossip = b"\x01" + struct.pack(">QIQ", int(time.time()), 1, 1) + b"\0" * 10 + b"\xff\xff" \
            + socket.inet_aton("10.1.2.3") + struct.pack(">H", 8444)
        client.sendall(frame("addr", gossip))
        second, kind, host, port = request(proxy)
        assert (kind, host, port) == (1, "10.1.2.3", 8444), ("dials the learned address", kind, host, port)
        second.close()
        client.close()

    check(process, bootstrapped)

    # -b, a private network: no bootstrap host is asked for, by name or otherwise.
    process = node(pathlib.Path(temporary) / "private", proxy_port, "-b")

    def private():
        proxy.settimeout(4)
        try:
            client, kind, host, port = request(proxy)
        except socket.timeout:
            return
        raise AssertionError(("a node told not to bootstrap reached for", kind, host, port))

    check(process, private)
    proxy.close()
    print("PASS: bootstrap by name through the proxy, learned address dialed through it, peers.json, no bootstrap with -b")
