"""Whether the node says that it has caught up with the network; loopback only."""
import asyncio
import hashlib
import json
import re
import sqlite3
import struct
import time
import unittest

from node_harness import NodeCase, inv_payload, peer_version
from peer_probe import frame  # node_harness puts it on the path

WRONG = r'The clock of this computer is (\d+) seconds (ahead of|behind) the others'
RIGHT = r'The clock of this computer is right again'


def sha(data):
    return hashlib.sha512(data).digest()


def worked_object(number=0):
    """A getpubkey with a real, minimum-difficulty proof of work, made as tests/relay_test.py
    makes it: its hash and its payload. Another number makes another object."""
    rest = struct.pack('>QI', int(time.time()) + 3600, 0) + b'\x04\x01' + sha(b'%d' % number)[:32]
    length = 8 + len(rest)
    target = (1 << 64) // (1000 * (length + 1000 + (length + 1000) * 3600 // 65536))
    initial = sha(rest)
    nonce = 0
    while int.from_bytes(sha(sha(struct.pack('>Q', nonce) + initial))[:8], 'big') > target:
        nonce += 1
    payload = struct.pack('>Q', nonce) + rest
    return sha(sha(payload))[:32], payload


class CatchUp(NodeCase):
    def stored(self, digest):
        """The payload the node's store holds under a hash, or None."""
        database = sqlite3.connect((self.root / 'objects.sqlite').as_uri() + '?mode=ro', uri=True)
        try:
            row = database.execute('SELECT payload FROM objects WHERE hash=?',
                                   (digest,)).fetchone()
        finally:
            database.close()
        return row and row[0]

    async def test_three_lists_are_enough(self):
        await self.start(await self.listeners(3, inv=[]))
        await self.until(lambda: self.status().get('caught_up') is True, 10)
        self.assertEqual(self.status()['lists'], 3)

    async def test_a_connection_is_no_list(self):
        await self.start(await self.listeners(3))
        await self.until(lambda: self.status().get('peers') == 3, 10)
        await self.never(lambda: self.status().get('lists') or self.status().get('caught_up'), 3)

    async def test_two_lists_are_not_enough_yet(self):
        await self.start(await self.listeners(2, inv=[]))
        await self.until(lambda: self.status().get('lists') == 2, 10)
        await self.never(lambda: self.status().get('caught_up'), 3)

    # Anybody can connect to the node, somebody who was removed from a group included.
    async def test_incoming_peers_do_not_count(self):
        listen = await self.dead_port()
        await self.start(listen=listen)
        await self.until(lambda: self.status().get('listen_port') == listen, 10)
        for _ in range(3):
            self.assertTrue(await self.inbound(listen, inv=[]))
        await self.until(lambda: self.status().get('established_incoming') == 3, 10)
        await self.never(lambda: self.status().get('lists') or self.status().get('caught_up'), 3)

    # What such a peer lists must not hold the judgement up either.
    async def test_what_an_incoming_peer_lists_does_not_count(self):
        ports = await self.listeners(2, inv=[])
        listen = await self.dead_port()
        third = await self.dead_port()
        await self.start([*ports, third], listen=listen)
        await self.until(lambda: self.status().get('listen_port') == listen, 10)
        await self.until(lambda: self.status().get('lists') == 2, 10)
        self.assertTrue(await self.inbound(listen, inv=[b'\x07' * 32]))
        await self.until(lambda: self.status().get('pending', 0) >= 1, 10)
        await self.never(lambda: (self.status().get('lists') or 0) > 2
                         or self.status().get('caught_up'), 3)
        await self.serve_on(third, inv=[])
        # The third is tried again within seconds. Had the hash counted, only two minutes
        # without progress would have ended the wait.
        await self.until(lambda: self.status().get('caught_up') is True, 30)
        self.assertGreaterEqual(self.status()['pending'], 1)

    async def test_an_object_that_is_still_to_come_keeps_it_waiting(self):
        await self.start(await self.listeners(3, inv=[b'\x07' * 32]))
        await self.until(lambda: self.status().get('lists') == 3, 10)
        self.assertGreaterEqual(self.status()['pending'], 1)
        await self.never(lambda: self.status().get('caught_up'), 3)

    # The app reads the node's store after the status: what the answer rests on has to be in there.
    # A commit takes milliseconds, so the test holds the store's write lock to make the node wait.
    async def test_what_was_listed_is_in_the_store_when_it_says_so(self):
        digest, payload = await asyncio.to_thread(worked_object)
        ports = await self.listeners(3, inv=[digest])
        await self.start(ports)
        await self.until(lambda: self.status().get('lists') == 3, 10)
        lock = sqlite3.connect(self.root / 'objects.sqlite', isolation_level=None)
        lock.execute('BEGIN IMMEDIATE')
        try:
            writer = next(w for w in self.writers if w.get_extra_info('sockname')[1] == ports[0])
            writer.write(frame('object', payload))
            await writer.drain()
            # The node gives up on a busy store after 5 s: the lock is held for less.
            await self.never(lambda: self.status().get('caught_up'), 1)
        finally:
            lock.execute('ROLLBACK')
            lock.close()
        await self.until(lambda: self.status().get('caught_up') is True, 5)
        self.assertEqual(self.stored(digest), payload)

    # notbit's nodes, ynotbit's among them, send a long list in pieces of 252 hashes. The peer
    # has told what it has when the last one has come, not with the first.
    async def test_a_list_in_pieces_counts_with_its_last_one(self):
        first, first_payload = await asyncio.to_thread(worked_object, 0)
        last, last_payload = await asyncio.to_thread(worked_object, 1)
        # The first piece names one object again and again: it comes at once, and nothing else
        # is missing then.
        ports = await self.listeners(3, inv=[first] * 252,
                                     objects={first: first_payload, last: last_payload})
        await self.start(ports)
        await self.until(lambda: self.status().get('peers') == 3, 10)
        await self.until(lambda: self.stored(first) == first_payload, 10)
        await self.never(lambda: self.status().get('lists') or self.status().get('caught_up'), 3)
        for writer in self.writers:
            writer.write(frame('inv', inv_payload([last])))
            await writer.drain()

        def arrived():
            done = self.status().get('caught_up') is True  # read before the store is
            there = self.stored(first) == first_payload and self.stored(last) == last_payload
            self.assertTrue(there or not done, 'caught up without the objects')
            return there and done
        await self.until(arrived, 10)

    # Asked of one peer, listed by others too, and then the first one goes.
    async def test_an_object_asked_of_a_peer_that_goes_is_asked_of_the_others(self):
        digest, payload = await asyncio.to_thread(worked_object)
        (a,) = await self.listeners(1, inv=[digest])
        b, c = await self.dead_port(), await self.dead_port()
        await self.start([a, b, c])
        # A has to be asked before the others list it, or they would queue it anyway.
        await self.until(lambda: (a, digest) in self.asked, 10)
        for port in (b, c):
            await self.serve_on(port, inv=[digest], objects={digest: payload})
        await self.until(lambda: self.status().get('lists') == 3, 30)
        # Kept for the others too, and still one object to download.
        self.assertEqual(self.status()['pending'], 1)
        self.assertIsNone(self.stored(digest))
        await self.lose(a)

        def arrived():
            done = self.status().get('caught_up') is True  # read before the store is
            there = self.stored(digest) == payload
            self.assertTrue(there or not done, 'caught up without the object')
            return there and done
        await self.until(arrived, 10)

    async def fill_the_queue_and_send(self, listed, frames):
        """One peer is asked for X and never hands it out. A second one fills its queue with X,
        by listing it so many times, and then sends the frames: no status may get old."""
        x = b'\x07' * 32
        (first,) = await self.listeners(1, inv=[x])
        (second,) = await self.listeners(1)  # says nothing of its own accord
        await self.start([first, second])
        await self.until(lambda: (first, x) in self.asked and self.status().get('peers') == 2, 10)
        writer = next(w for w in self.writers if w.get_extra_info('sockname')[1] == second)
        writer.write(frame('inv', inv_payload([x] * listed)) + b''.join(frames(x)))
        oldest, end = 0, time.monotonic() + 8
        while time.monotonic() < end:
            status = self.status()
            if 'time' in status:  # the second in which it was written
                oldest = max(oldest, time.time() - status['time'])
            await asyncio.sleep(.1)
        self.assertLess(oldest, 4, f'a status was {oldest:.1f} s old')

    # What another peer is asked for is kept for this one too, as often as it is listed. Walking
    # all of that for every inv took all of the node's time, so that nothing else was done.
    async def test_a_peer_that_repeats_itself_does_not_hold_the_node_up(self):
        await self.fill_the_queue_and_send(50000, lambda x: [frame('inv', inv_payload([x]))] * 20000)

    # Nor may new hashes do that, which find the queue full.
    async def test_a_peer_with_a_full_queue_does_not_hold_the_node_up(self):
        await self.fill_the_queue_and_send(50000, lambda x: [
            frame('inv', inv_payload([sha(b'nobody has %d' % i)[:32]])) for i in range(20000)])

    # Nor one that keeps room for one more, and hands out for every hash that it lists an
    # object that is rejected, for want of proof of work: each leaves the room free again.
    async def test_a_peer_that_sends_bad_objects_does_not_hold_the_node_up(self):
        expires = int(time.time()) + 3600
        bad = [struct.pack('>QQI', i, expires, 0) + b'\x04\x01' + sha(b'bad %d' % i)[:32]
               for i in range(40000)]
        await self.fill_the_queue_and_send(49999, lambda x: [
            frame('inv', inv_payload([sha(sha(o))[:32]])) + frame('object', o) for o in bad])

    # An inv asks for nothing by itself, the next pump does: the node has to wake for it, also
    # when it has nothing else to do. Each hash but the first is listed just after a pump.
    async def test_what_is_listed_is_asked_for_within_half_a_second(self):
        bad = [struct.pack('>QQI', i, int(time.time()) + 3600, 0) + b'\x04\x01' + sha(b'soon %d' % i)[:32]
               for i in range(3)]
        objects = {sha(sha(o))[:32]: o for o in bad}  # rejected, so that nothing stays asked for
        (port,) = await self.listeners(1, inv=[], objects=objects)
        await self.start([port])
        await self.until(lambda: self.status().get('peers') == 1, 10)
        for digest in objects:
            listed = time.monotonic()
            self.writers[0].write(frame('inv', inv_payload([digest])))
            await self.until(lambda: (port, digest) in self.asked, 5)
            took = time.monotonic() - listed
            self.assertLess(took, .6, f'asked for after {took:.2f} s')

    # What is listed once three peers have told is new: it comes by itself, and is not waited for.
    async def test_what_is_listed_later_is_not_waited_for(self):
        digest, payload = await asyncio.to_thread(worked_object)
        first = await self.listeners(3, inv=[digest])
        later = await self.dead_port()
        await self.start([*first, later])
        await self.until(lambda: self.status().get('lists') == 3, 10)
        await self.serve_on(later, inv=[sha(b'an object that nobody has')[:32]])
        await self.until(lambda: self.status().get('lists') == 4, 30)
        self.assertFalse(self.status()['caught_up'])
        writer = next(w for w in self.writers if w.get_extra_info('sockname')[1] == first[0])
        writer.write(frame('object', payload))
        await writer.drain()
        await self.until(lambda: self.status().get('caught_up') is True, 5)
        self.assertGreaterEqual(self.status()['pending'], 1)

    async def test_the_count_starts_again_with_the_last_connection(self):
        listen = await self.dead_port()
        ports = await self.listeners(3, inv=[])
        await self.start(ports, listen=listen)
        await self.until(lambda: self.status().get('listen_port') == listen, 10)
        # This one stays: what a peer that connected to us has told does not count.
        self.assertTrue(await self.inbound(listen, inv=[]))
        await self.until(lambda: self.status().get('caught_up') is True, 10)

        await self.lose(ports[0])
        await self.until(lambda: self.status().get('established_outgoing') == 2, 5)
        await self.never(lambda: self.status().get('caught_up') is False, 2)

        def started_again():
            status = self.status()
            return (status.get('lists') == 0 and status.get('caught_up') is False
                    and status.get('established_incoming') == 1)
        for port in ports[1:]:
            await self.lose(port)
        await self.until(started_again, 5)


class Clock(NodeCase):
    """Whether the node says that it has caught up while its clock is far from the peers'. What
    a group signs has a time, and a state made by a clock far ahead stops the group."""

    def logged(self, log, pattern):
        """What the node's log says that matches the pattern, one entry a line."""
        return re.findall(pattern, log.read_text(errors='replace')) if log.exists() else []

    def assert_said_wrong_once(self, log, way):
        (seconds, said), = self.logged(log, WRONG)
        self.assertEqual(said, way)
        self.assertAlmostEqual(int(seconds), 7200, delta=5)

    def peers(self):
        """The list that the node writes by replacing it. Windows refuses to open it at the moment
        of the replacement; the next try reads the new one."""
        for _ in range(200):
            try:
                return json.loads((self.root / 'peers.json').read_text())
            except PermissionError:
                time.sleep(.01)
        return json.loads((self.root / 'peers.json').read_text())

    async def test_two_hours_ahead_of_the_others_is_not_caught_up(self):
        log = self.root / 'node.log'
        ports = await self.listeners(3, inv=[], ahead=-7200)
        await self.start(ports, extra=['-l', str(log)])
        await self.until(lambda: self.status().get('lists') == 3, 10)
        self.assertEqual(self.status()['established_outgoing'], 3)
        self.assertAlmostEqual(self.status()['clock_off'], 7200, delta=5)
        # The number stays what it was, however old the connections get.
        await self.never(lambda: self.status().get('caught_up')
                         or abs(self.status().get('clock_off', 7200) - 7200) > 5, 7)
        self.assert_said_wrong_once(log, 'ahead of')

        # With nobody connected nobody says anything, so what was so stays.
        for port in ports:
            await self.lose(port)
        await self.until(lambda: self.status().get('lists') == 0
                         and self.status().get('peers') == 0, 10)
        await self.never(lambda: self.logged(log, RIGHT)
                         or abs(self.status().get('clock_off', 7200) - 7200) > 5, 1)
        for port in ports:
            await self.serve_on(port, inv=[])
        await self.until(lambda: self.status().get('caught_up') is True, 30)
        self.assertLessEqual(abs(self.status()['clock_off']), 5)
        await self.until(lambda: self.logged(log, RIGHT), 5)
        self.assertEqual(len(self.logged(log, RIGHT)), 1)
        self.assert_said_wrong_once(log, 'ahead of')

    async def test_two_hours_behind_the_others_is_not_caught_up(self):
        log = self.root / 'node.log'
        await self.start(await self.listeners(3, inv=[], ahead=7200), extra=['-l', str(log)])
        await self.until(lambda: self.status().get('lists') == 3, 10)
        self.assertAlmostEqual(self.status()['clock_off'], -7200, delta=5)
        self.assertIs(self.status()['caught_up'], False)
        await self.until(lambda: self.logged(log, WRONG), 5)
        self.assert_said_wrong_once(log, 'behind')

    # One peer that is wrong, or lies, changes nothing.
    async def test_one_clock_of_three_changes_nothing(self):
        ports = await self.listeners(2, inv=[])
        ports += await self.listeners(1, inv=[], ahead=-7200)
        await self.start(ports)
        await self.until(lambda: self.status().get('caught_up') is True, 10)
        self.assertEqual(self.status()['lists'], 3)
        self.assertLessEqual(abs(self.status()['clock_off']), 5)

    # That the peers that told are gone does not make a wrong clock right, and one that is left
    # and has told nothing says nothing about it.
    async def test_a_wrong_clock_stays_wrong_while_nobody_tells(self):
        log = self.root / 'node.log'
        told = await self.listeners(3, inv=[], ahead=-7200)
        (wrong,) = await self.listeners(1, ahead=-7200)  # says nothing of its own accord
        (right,) = await self.listeners(1)  # nor does this one
        await self.start([*told, wrong, right], extra=['-l', str(log)])
        await self.until(lambda: self.status().get('peers') == 5
                         and self.status().get('lists') == 3, 10)

        def tell(port):
            next(w for w in self.writers
                 if w.get_extra_info('sockname')[1] == port).write(frame('inv', inv_payload([])))

        for port in told:
            await self.lose(port)
        await self.until(lambda: self.status().get('peers') == 2, 10)
        kept = self.status()['clock_off']
        self.assertAlmostEqual(kept, 7200, delta=5)
        await self.never(lambda: self.status().get('caught_up')
                         or self.status().get('clock_off', kept) != kept, 3)
        self.assertEqual(self.status()['lists'], 3)  # the count did not start again
        tell(wrong)
        await self.until(lambda: self.status().get('lists') == 4, 10)
        self.assertIs(self.status()['caught_up'], False)
        self.assertEqual(self.logged(log, RIGHT), [])
        self.assert_said_wrong_once(log, 'ahead of')  # not once more
        tell(right)
        await self.until(lambda: self.status().get('caught_up') is True, 10)
        self.assertLessEqual(abs(self.status()['clock_off']), 5)
        await self.until(lambda: self.logged(log, RIGHT), 5)
        self.assert_said_wrong_once(log, 'ahead of')

    # What a peer's clock shows, and since when it is there, is in its first version: another
    # one would be a second say about the clock, and two more minutes before silence counts.
    # One peer that has told is enough to say that this clock is wrong.
    async def test_a_second_version_changes_nothing(self):
        log = self.root / 'node.log'
        (port,) = await self.listeners(1, inv=[], ahead=-7200)
        await self.start([port], extra=['-l', str(log)])
        await self.until(lambda: self.status().get('lists') == 1, 10)
        await asyncio.sleep(3)  # so that how long it has been there can show it
        self.writers[0].write(frame('version', peer_version(port)))  # now with the right time
        await self.writers[0].drain()
        await self.never(lambda: abs(self.status().get('clock_off', 7200) - 7200) > 5, 3)
        self.assert_said_wrong_once(log, 'ahead of')
        self.assertEqual(self.logged(log, RIGHT), [])
        (peer,) = self.peers()
        self.assertGreaterEqual(peer['seconds'], 5)  # from the first one

    # Only peers that have told what they have say anything about the clock. What was counted
    # stays while it is wrong: the node has caught up again as soon as it is right.
    async def test_only_peers_that_have_told_say_how_late_it_is(self):
        told = await self.listeners(3, inv=[])
        silent = await self.listeners(4, ahead=-7200)  # say nothing of their own accord
        await self.start([*told, *silent])
        await self.until(lambda: self.status().get('peers') == 7
                         and self.status().get('caught_up') is True, 10)
        await self.never(lambda: self.status().get('caught_up') is False, 2)
        self.assertLessEqual(abs(self.status()['clock_off']), 5)
        for writer in self.writers:
            if writer.get_extra_info('sockname')[1] in silent:
                writer.write(frame('inv', inv_payload([])))
        await self.until(lambda: self.status().get('lists') == 7, 10)
        self.assertIs(self.status()['caught_up'], False)
        self.assertAlmostEqual(self.status()['clock_off'], 7200, delta=5)
        for port in silent:
            await self.lose(port)
        await self.until(lambda: self.status().get('caught_up') is True, 10)
        self.assertEqual(self.status()['lists'], 7)  # counted before, not again

    # Anybody can connect to the node: what their clocks say counts for nothing.
    async def test_the_clocks_of_incoming_peers_change_nothing(self):
        listen = await self.dead_port()
        ports = await self.listeners(3)  # say nothing of their own accord
        await self.start(ports, listen=listen)
        await self.until(lambda: self.status().get('listen_port') == listen
                         and self.status().get('peers') == 3, 10)
        for _ in range(4):
            self.assertTrue(await self.inbound(listen, inv=[], ahead=-7200))
        await self.until(lambda: self.status().get('established_incoming') == 4, 10)
        await self.never(lambda: self.status().get('clock_off'), 2)
        self.assertEqual(self.status()['clock_off'], 0)  # nobody has told
        for writer in self.writers:
            if writer.get_extra_info('sockname')[1] in ports:
                writer.write(frame('inv', inv_payload([])))
        await self.until(lambda: self.status().get('caught_up') is True, 10)
        self.assertLessEqual(abs(self.status()['clock_off']), 5)


if __name__ == '__main__':
    unittest.main()
