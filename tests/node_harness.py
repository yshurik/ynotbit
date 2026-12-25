"""The node under test and fake peers on loopback, for the tests that run a real node."""
import asyncio
import json
import os
from pathlib import Path
import struct
import sys
import tempfile
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'scripts'))
from peer_probe import frame, receive, varint, version

BINARY = sys.argv.pop(1)
BACKEND = os.environ.get('YNOTBIT_TEST_NODE_FLAG', '--node')


def peer_version(port, ahead=0):
    """The version of a fake peer whose clock is "ahead" seconds ahead of this computer's."""
    payload = version('127.0.0.1', port)
    # The time comes after the protocol version (4 bytes) and the services (8).
    return payload[:12] + struct.pack('>q', int(time.time()) + ahead) + payload[20:]


def inv_payload(hashes):
    """The payload of an inv: how many, fewer than 65536, and the hashes."""
    count = len(hashes)
    prefix = bytes([count]) if count < 253 else b'\xfd' + struct.pack('>H', count)
    return prefix + b''.join(hashes)


class NodeCase(unittest.IsolatedAsyncioTestCase):
    async def asyncSetUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.servers, self.writers, self.tasks = [], [], []
        self.accepted = 0
        self.closed = 0
        self.delay = 0  # how long a fake peer takes to answer the node's version
        self.asked = set()  # (a fake peer's port, a hash the node asked it for)
        self.process = None
        self.log = tempfile.TemporaryFile()

    async def asyncTearDown(self):
        if self.process and self.process.returncode is None:
            self.process.terminate()
            await asyncio.wait_for(self.process.wait(), 5)
        for w in self.writers:
            w.close()
        for s in self.servers:
            s.close()
            await s.wait_closed()
        for task in self.tasks:
            task.cancel()
        await asyncio.gather(*self.tasks, return_exceptions=True)
        self.log.close()
        self.tmp.cleanup()

    def handler(self, mode='healthy', inv=None, objects=None, ahead=0):
        """A fake peer. With "inv" it says what it has right after the handshake (an empty
        list is an inv with nothing in it), with "objects" it hands out what is asked for.
        What is asked of it goes into self.asked. Its clock is "ahead" seconds ahead of
        this computer's."""
        async def serve(reader, writer):
            self.accepted += 1
            ordinal = self.accepted
            self.writers.append(writer)
            try:
                command, _ = await receive(reader)
                self.assertEqual(command, 'version')
                await asyncio.sleep(self.delay)
                if mode == 'fatal':
                    reason = b'Server full'
                    writer.write(frame('error', b'\2\0\0' + bytes([len(reason)]) + reason))
                elif mode == 'malformed':
                    writer.write(frame('error', b'\xfd'))
                elif mode == 'healthy' or (mode == 'starve' and (ordinal == 1 or ordinal > 8)):
                    port = writer.get_extra_info('sockname')[1]
                    writer.write(frame('version', peer_version(port, ahead)) + frame('verack'))
                await writer.drain()
                while True:
                    command, payload = await receive(reader)
                    if command == 'ping':
                        writer.write(frame('pong'))
                        await writer.drain()
                    elif command == 'verack' and inv is not None:
                        writer.write(frame('inv', inv_payload(inv)))
                        await writer.drain()
                    elif command == 'getdata':
                        count, offset = varint(payload)
                        for i in range(count):
                            wanted = payload[offset + 32 * i:offset + 32 * (i + 1)]
                            self.asked.add((writer.get_extra_info('sockname')[1], wanted))
                            if objects and wanted in objects:
                                writer.write(frame('object', objects[wanted]))
                        await writer.drain()
            except (OSError, asyncio.IncompleteReadError):
                self.closed += 1
        def handle(r, w):
            self.tasks.append(asyncio.create_task(serve(r, w)))
        return handle

    async def listeners(self, count, mode='healthy', inv=None, objects=None, ahead=0):
        result = []
        for _ in range(count):
            s = await asyncio.start_server(self.handler(mode, inv, objects, ahead),
                                           '127.0.0.1', 0)
            self.servers.append(s)
            result.append(s.sockets[0].getsockname()[1])
        return result

    async def serve_on(self, port, mode='healthy', inv=None, objects=None, ahead=0):
        """A listener on a port chosen earlier: a peer that is back."""
        s = await asyncio.start_server(self.handler(mode, inv, objects, ahead),
                                       '127.0.0.1', port)
        self.servers.append(s)
        return s

    async def lose(self, port):
        """Ends the connection to the fake peer on a port, and stops listening there."""
        # Connections first: since Python 3.12 wait_closed() waits for them.
        for writer in self.writers:
            if writer.get_extra_info('sockname')[1] == port:
                writer.close()
        (server,) = [s for s in self.servers
                     if s.sockets and s.sockets[0].getsockname()[1] == port]
        server.close()
        await server.wait_closed()

    async def dead_port(self):
        """A port nobody listens on, yet."""
        s = await asyncio.start_server(lambda r, w: None, '127.0.0.1', 0)
        port = s.sockets[0].getsockname()[1]
        s.close()
        await s.wait_closed()
        return port

    def saved(self, port):
        """What the node saved of one endpoint in peer-state-v1.txt, once it has."""
        try:
            text = (self.root / 'peer-state-v1.txt').read_text()
        except OSError:
            return None
        for line in text.splitlines():
            f = line.split(',')
            if len(f) >= 8 and f[3] == f'127.0.0.1:{port}':
                return {'success': int(f[4]), 'attempt': int(f[5]), 'retry': int(f[6]),
                        'failures': int(f[7])}
        return None

    async def start(self, ports=(), explicit=True, extra=(), listen=None, env=None):
        cmd = [BINARY, BACKEND, '-D', str(self.root), '-b', '-B', '-L']
        cmd += ['-a', f'127.0.0.1:{listen}'] if listen else ['-i']
        if explicit:
            cmd.append('-e')
        for port in ports:
            cmd += ['-P', f'127.0.0.1:{port}']
        cmd += list(extra)
        self.process = await self.spawn(cmd, None if env is None else {**os.environ, **env})
        self.started = time.monotonic()

    async def spawn(self, command, env):
        """Starts the node. What comes back is used as an asyncio process is: returncode,
        send_signal(), terminate() and an awaitable wait()."""
        return await asyncio.create_subprocess_exec(*command, stdout=self.log, stderr=self.log,
                                                    env=env)

    async def inbound(self, port, inv=None, ahead=0):
        """A peer that dials the node and completes the handshake; False if it is not let in."""
        try:
            reader, writer = await asyncio.wait_for(asyncio.open_connection('127.0.0.1', port), 3)
        except (OSError, asyncio.TimeoutError):
            return False
        self.writers.append(writer)
        try:
            writer.write(frame('version', peer_version(1, ahead)))
            await writer.drain()
            got = set()
            while not {'version', 'verack'} <= got:
                command, _ = await asyncio.wait_for(receive(reader), 4)
                got.add(command)
            writer.write(frame('verack'))
            if inv is not None:
                writer.write(frame('inv', inv_payload(inv)))
            await writer.drain()
        except (OSError, asyncio.TimeoutError, asyncio.IncompleteReadError):
            return False

        async def read():
            try:
                while True:
                    await receive(reader)
            except (OSError, asyncio.IncompleteReadError, ValueError):
                pass
        self.tasks.append(asyncio.create_task(read()))
        return True

    async def inbound_peers(self, count, extra=()):
        s = await asyncio.start_server(lambda r, w: None, '127.0.0.1', 0)
        port = s.sockets[0].getsockname()[1]
        s.close()
        await s.wait_closed()
        await self.start(listen=port, extra=extra)
        await self.until(lambda: 'listen_port' in self.status() and self.status()['listen_port'], 10)
        results = await asyncio.gather(*[self.inbound(port) for _ in range(count)])
        return sum(results)

    def status(self):
        if self.process.returncode is not None:
            self.log.seek(0)
            self.fail(f'relay exited {self.process.returncode}: {self.log.read().decode(errors="replace")}')
        p = self.root / 'status.json'
        for _ in range(5):
            try:
                return json.loads(p.read_text()) if p.exists() else {}
            except PermissionError:
                # Windows refuses opens while the relay atomically replaces the
                # file; the new one is there in a moment.
                time.sleep(.02)
        return {}

    async def until(self, predicate, seconds):
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.status()
            if predicate():
                return
            await asyncio.sleep(.05)
        self.fail(f'condition not met in {seconds}s; accepted={self.accepted}, closed={self.closed}, status={self.status()}')

    async def never(self, predicate, seconds):
        """Fails as soon as the predicate holds. A status that cannot be read is {}, so a
        predicate has to take a missing key as "does not hold"."""
        end = time.monotonic() + seconds
        while time.monotonic() < end:
            self.status()
            if predicate():
                self.fail(f'condition met; accepted={self.accepted}, closed={self.closed}, status={self.status()}')
            await asyncio.sleep(.05)
