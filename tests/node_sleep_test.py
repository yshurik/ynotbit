"""What the node does after the computer has slept; loopback only.

A process that is stopped and continued sees what a sleep looks like: its clock has jumped.
"""
import asyncio
import signal
import subprocess
import time
import unittest

from node_harness import NodeCase


class Node:
    """The node's process without asyncio's child watcher. On macOS with a recent Python
    (seen with 3.14.8) that one takes a child that is only stopped for one that has ended,
    and then waits for its end on the event loop's own thread, which so never gets to let
    it go on."""

    def __init__(self, process):
        self.process = process

    @property
    def returncode(self):
        return self.process.poll()

    def send_signal(self, number):
        self.process.send_signal(number)

    def terminate(self):
        self.process.terminate()

    async def wait(self):
        try:
            return await asyncio.to_thread(self.process.wait)
        except asyncio.CancelledError:
            self.process.kill()  # it did not end in the time it was given
            raise


@unittest.skipUnless(hasattr(signal, 'SIGSTOP'), 'a process cannot be stopped here')
class Sleep(NodeCase):
    async def spawn(self, command, env):
        return Node(subprocess.Popen(command, stdout=self.log, stderr=self.log, env=env))

    async def asyncTearDown(self):
        # A stopped process does not take the SIGTERM that ends it.
        if self.process and self.process.returncode is None:
            self.process.send_signal(signal.SIGCONT)
        await super().asyncTearDown()

    async def nap(self, seconds, meanwhile=None):
        """Stops the node for some seconds, does "meanwhile" while it is stopped, and returns
        the time at which it let the node go on."""
        self.process.send_signal(signal.SIGSTOP)
        if meanwhile:
            await meanwhile()
        await asyncio.sleep(seconds)
        # Just after a second has begun: the first status that the node writes then is there
        # to be read until the next one begins.
        await asyncio.sleep(1.05 - time.time() % 1)
        woken = time.time()
        self.process.send_signal(signal.SIGCONT)
        return woken

    # No status that is written after the wake may say what was so before the sleep.
    async def test_after_a_sleep_the_connections_are_made_again(self):
        listen = await self.dead_port()  # where the node will listen
        await self.start(await self.listeners(3, inv=[]), listen=listen,
                         env={'YNOTBIT_SLEEP_SECONDS': '2'})
        await self.until(lambda: self.status().get('listen_port'), 10)
        self.assertTrue(await self.inbound(listen))
        await self.until(lambda: self.status().get('caught_up') is True
                         and self.status().get('peers') == 4, 10)
        # The new connections come about slowly, so that a test that looks late still finds
        # what the node said before it had them.
        self.delay = 2
        woken = int(await self.nap(4))
        seen = []

        def written_after_the_wake():
            status = self.status()
            if status.get('time', 0) < woken:
                return False
            seen.append(status)
            return True
        await self.until(written_after_the_wake, 10)
        self.assertEqual({key: seen[0][key] for key in ('peers', 'lists', 'caught_up')},
                         {'peers': 0, 'lists': 0, 'caught_up': False})
        await self.until(lambda: self.closed >= 3 and self.accepted >= 6
                         and self.status().get('caught_up') is True, 10)

    async def test_a_short_pause_keeps_the_connections(self):
        await self.start(await self.listeners(3, inv=[]), env={'YNOTBIT_SLEEP_SECONDS': '10'})
        await self.until(lambda: self.status().get('caught_up') is True, 10)
        await self.nap(2)
        await self.never(lambda: self.closed or self.accepted > 3
                         or self.status().get('caught_up') is False, 3)
        self.assertIs(self.status().get('caught_up'), True)

    async def connected_to_a_peer_that_has_worked(self):
        """The node with one peer that it knows from before, connected: the peer's port."""
        (port,) = await self.listeners(1, inv=[])
        now = int(time.time())
        (self.root / 'peer-state-v1.txt').write_text(
            f'{now - 3600},1,1,127.0.0.1:{port},{now - 3600},{now - 3600},0,0\n')
        await self.start(explicit=False, env={'YNOTBIT_SLEEP_SECONDS': '2'})
        await self.until(lambda: self.status().get('peers') == 1, 10)
        return port

    # Right after a wake it may be our own network that is not back yet.
    async def test_a_peer_that_is_not_back_yet_is_tried_again_in_seconds(self):
        port = await self.connected_to_a_peer_that_has_worked()
        attempts = self.status()['attempts']
        # Its server and its connection are gone when the node goes on.
        await self.nap(4, lambda: self.lose(port))
        # Two more, each 5 to 9 s after the failure before it, plus up to a second until the
        # node comes round to it: 20 s at most. Without the rule the address waits a minute
        # or more after the first of them.
        await self.until(lambda: self.status().get('attempts', 0) >= attempts + 2, 30)
        self.assertEqual(self.saved(port)['failures'], 0)
        await self.serve_on(port, inv=[])
        await self.until(lambda: self.status().get('peers') == 1, 15)

    # A peer that says no is there, and so is the network: the wake changes nothing.
    async def test_a_peer_that_refuses_is_left_alone_as_ever(self):
        port = await self.connected_to_a_peer_that_has_worked()

        async def back_and_full():
            await self.lose(port)
            await self.serve_on(port, mode='fatal')
        await self.nap(4, back_and_full)
        # The refusal comes with the first redial, 10 s after the wake at most, and what is
        # saved of it is written at most every 2 s.
        await self.until(lambda: (self.saved(port) or {}).get('failures') == 1, 20)
        # A status from after that: it counts the attempt that was refused.
        seen = int(time.time())
        await self.until(lambda: self.status().get('time', 0) > seen, 5)
        self.assertEqual(self.status()['rejections'], 1)  # the failure is the refusal
        attempts = self.status()['attempts']
        await self.never(lambda: self.status().get('attempts', 0) > attempts, 10)


if __name__ == '__main__':
    unittest.main()
