"""The harness takes the test executable's messages out of the output, in any fragmentation."""

import os
import socket
import threading
import time
import unittest
from unittest.mock import Mock, patch

import terminal_support
from test_context import main as test_main
from terminal_support import ObservedScreen, PosixTerminal, TerminalStream
from terminal_sync import FIRST_MARKER, MARKERS, Message, ProtocolError, SyncParser, marker

POSIX = "POSIX pseudo-terminal reads; ConPTY is not synchronized yet"

# Output around the messages that must reach the screen unchanged: an OSC 8 hyperlink, an OSC 52
# copy, a Kitty graphics transfer, a title and plain text with a lone Esc key echo.
OTHER = (
    b"\x1b]8;id=1;https://papo.invalid/\x1b\\link\x1b]8;;\x1b\\"
    b"\x1b]52;c;am9zw6k=\x07"
    b"\x1b_Gi=1,a=T,f=24;AAAA\x1b\\"
    b"\x1b]0;Papo\x07"
    b"jos\xc3\xa9 \x1b[1;31mred\x1b[m"
)
MESSAGES = (
    (b"\x1b]7777;r;24;80\x07", Message("r", (24, 80))),
    (b"\x1b]7777;b;7\x07", Message("b", (7,))),
    (b"\x1b]7777;e;7;24;80\x1b\\", Message("e", (7, 24, 80))),
    (b"\x1b]7777;a;63;7;2;1\x07", Message("a", (63, 7, 2, 1))),
    (b"\x1b]7777;p;0;3\x07", Message("p", (0, 3))),
)


def parse(pieces):
    parser = SyncParser()
    visible, messages = b"", []
    for piece in pieces:
        shown, found = parser.feed(piece)
        visible += shown
        messages += found
    return visible, messages, parser.tail


class SyncParserTests(unittest.TestCase):
    def test_every_split_keeps_other_output_and_the_messages_in_order(self):
        data = OTHER
        for raw, _ in MESSAGES:
            data += raw + OTHER
        expected = [message for _, message in MESSAGES]
        for first in range(len(data) + 1):
            with self.subTest(split=first):
                visible, messages, tail = parse((data[:first], data[first:]))
                self.assertEqual(visible, OTHER * (len(MESSAGES) + 1))
                self.assertEqual(messages, expected)
                self.assertEqual(tail, b"")

    def test_byte_by_byte_and_three_way_splits(self):
        data = b"".join(raw + OTHER[:9] for raw, _ in MESSAGES)
        visible, messages, _ = parse(bytes([value]) for value in data)
        self.assertEqual(visible, OTHER[:9] * len(MESSAGES))
        self.assertEqual(messages, [message for _, message in MESSAGES])
        for first in range(0, len(data), 3):
            for second in range(first, len(data), 5):
                visible, messages, _ = parse((data[:first], data[first:second], data[second:]))
                self.assertEqual(len(messages), len(MESSAGES))

    def test_held_start_is_only_a_possible_message(self):
        parser = SyncParser()
        self.assertEqual(parser.feed(b"text\x1b]77"), (b"text", []))
        self.assertEqual(parser.tail, b"\x1b]77")
        # Another OSC that shares the opening is released at once.
        self.assertEqual(parser.feed(b"8;;\x1b\\"), (b"\x1b]778;;\x1b\\", []))
        self.assertEqual(parser.feed(b"\x1b]0;t\x07"), (b"\x1b]0;t\x07", []))

    def test_malformed_messages_fail_instead_of_reaching_the_screen(self):
        for data in (
            b"\x1b]7777;a;1;2;3\x07",  # Too few numbers.
            b"\x1b]7777;p;1;2;3\x07",  # Too many.
            b"\x1b]7777;x;1\x07",  # Unknown kind.
            b"\x1b]7777;p;-1\x07",
            b"\x1b]7777;p;nome\x07",
            b"\x1b]7777;p;" + b"1" * 90,
            b"\x1b]7777;P;1\x07",
        ):
            with self.subTest(data=data), self.assertRaises(ProtocolError):
                parse((data,))

    def test_markers_cover_the_reserved_private_characters_only(self):
        self.assertEqual(marker(0), "")
        self.assertEqual(marker(MARKERS - 1), "")
        for wrong in (-1, MARKERS):
            with self.assertRaises(ValueError):
                marker(wrong)


class Fixture:
    """A fixture that keeps some requests waiting, as MockServer.withhold() counts them."""

    def __init__(self, withheld=0):
        self.withheld = withheld


@unittest.skipIf(os.name == "nt", POSIX)
class SynchronizedTerminal(unittest.TestCase):
    """The harness against a simulated program: it answers markers as papo-tui-test does."""

    def setUp(self):
        receiver, self.program = socket.socketpair()
        self.addCleanup(receiver.close)
        self.addCleanup(self.program.close)
        terminal = PosixTerminal.__new__(PosixTerminal)
        terminal.sync = True
        terminal.master = receiver.fileno()
        terminal.slave = -1
        terminal.output = bytearray()
        terminal.arrivals = []
        terminal.screen = ObservedScreen(40, 2)
        terminal.stream = TerminalStream(terminal.screen)
        terminal.process = Mock(**{"poll.return_value": None})
        terminal._start_observing()
        self.addCleanup(terminal.reader.stop)
        self.terminal = terminal
        self.received = bytearray()
        self.fixtures = []
        patcher = patch.object(terminal_support, "servers", self.fixtures)
        patcher.start()
        self.addCleanup(patcher.stop)
        self.frame = 0

    def write(self, data):
        self.program.sendall(data)

    def draw(self, text, size=(2, 40)):
        self.frame += 1
        self.write(b"\x1b]7777;b;%d\x07" % self.frame + b"\x1b[H" + text.encode())
        self.write(b"\x1b]7777;e;%d;%d;%d\x07" % (self.frame, *size))

    def start(self, pending=(0, 0)):
        self.write(b"\x1b]7777;r;2;40\x07")
        self.draw("ready")
        self.write(b"\x1b]7777;p;%d;%d\x07" % pending)

    def answer(self, before_ack=None, pending=(0, 0), delay=0.0):
        """Read the keys up to the next marker, optionally draw, then acknowledge it."""

        def run():
            while True:
                data = self.program.recv(4096)
                if not data:
                    return
                self.received.extend(data)
                text = bytes(self.received).decode("utf-8", "ignore")
                found = [ord(c) - FIRST_MARKER for c in text if FIRST_MARKER <= ord(c) < 0xF5E0]
                if found:
                    break
            time.sleep(delay)
            if before_ack:
                self.draw(before_ack)
            self.write(b"\x1b]7777;a;%d;%d;%d;%d\x07" % (found[-1], self.frame, *pending))

        thread = threading.Thread(target=run)
        thread.start()
        self.addCleanup(thread.join, 5)
        return thread

    def test_opening_waits_for_the_first_frame_and_the_program_settled(self):
        threading.Timer(0.2, self.start).start()
        self.terminal.wait_first_screen()
        self.assertEqual(self.terminal.screen.display[0].rstrip(), "ready")

    def test_send_returns_after_the_acknowledged_frame_however_late(self):
        self.start()
        self.terminal.wait_first_screen()
        self.answer(before_ack="typed", delay=0.3)
        self.terminal.send("abc")
        self.assertEqual(self.terminal.screen.display[0].rstrip(), "typed")
        self.assertTrue(bytes(self.received).startswith(b"abc" + marker(0).encode()))
        self.assertEqual(self.terminal.output.count(b"7777"), 0)

    def test_read_waits_for_pending_work_except_what_a_fixture_withholds(self):
        self.start(pending=(1, 0))
        fixture = Fixture(withheld=1)
        self.fixtures.append(fixture)
        self.terminal.wait_first_screen()  # The one pending request is the withheld one.
        fixture.withheld = 0  # The test released it: the program must show the answer.
        later = threading.Timer(
            0.3, lambda: (self.draw("answer"), self.write(b"\x1b]7777;p;0;0\x07"))
        )
        later.start()
        self.addCleanup(later.join)
        self.terminal.read(0.01)
        self.assertEqual(self.terminal.screen.display[0].rstrip(), "answer")

    def test_a_program_that_never_settles_fails_with_its_state(self):
        self.start(pending=(2, 0))
        self.terminal._await(lambda: self.terminal._pending is not None, "no state")
        started = time.monotonic()
        with self.assertRaisesRegex(
            AssertionError, "(?s)did not settle in 0.3 s.*pending \\(2, 0\\), withheld 0.*ready"
        ):
            self.terminal.settle(0.3)
        self.assertLess(time.monotonic() - started, 2)

    def test_a_frame_written_in_pieces_is_never_read_halfway(self):
        self.start()
        self.terminal.wait_first_screen()
        self.write(b"\x1b]7777;b;9\x07\x1b[Htop")
        threading.Timer(0.3, self.write, [b" bottom\x1b]7777;e;9;2;40\x07"]).start()
        self.terminal.read(0.01)
        self.assertEqual(self.terminal.screen.display[0].rstrip(), "top bottom")

    def test_markers_stay_out_of_pastes_and_unfinished_sequences(self):
        self.start()
        self.terminal.wait_first_screen()
        for keys in ("\x1b[200~pasted", "\x1b[", "\x1bO", "\x1b]52;c;"):
            self.terminal._pasting = False
            with self.subTest(keys=keys):
                self.received.clear()
                self.terminal.send(keys)
                self.program.settimeout(1)
                self.received.extend(self.program.recv(4096))
                self.assertNotIn(marker(0).encode(), self.received)
                self.assertNotIn(marker(1).encode(), self.received)

    def test_out_of_order_or_unasked_answers_and_nested_frames_fail(self):
        self.start()
        self.terminal.wait_first_screen()
        for data in (b"\x1b]7777;a;5;1;0;0\x07", b"\x1b]7777;b;3\x07\x1b]7777;b;4\x07"):
            with self.subTest(data=data):
                self.write(data)
                with self.assertRaises(ProtocolError):
                    self.terminal.read(0.2)
                self.terminal._frame_open = None

    def test_a_resize_waits_for_the_frame_at_the_new_size(self):
        self.start()
        self.terminal.wait_first_screen()
        self.answer(before_ack="wide")  # Drawn at the old size: the resize must fail.
        with (
            patch.object(terminal_support.fcntl, "ioctl"),
            patch.object(terminal_support, "SYNC_LIMIT", 0.5),
            self.assertRaisesRegex(AssertionError, "No frame at 3x50"),
        ):
            self.terminal.resize(3, 50)

        def at_new_size():
            while marker(1).encode() not in self.received:
                self.received.extend(self.program.recv(4096))
            self.draw("wide", size=(4, 60))
            self.write(b"\x1b]7777;a;1;%d;0;0\x07" % self.frame)

        thread = threading.Thread(target=at_new_size)
        thread.start()
        self.addCleanup(thread.join, 5)
        with patch.object(terminal_support.fcntl, "ioctl"):
            self.terminal.resize(4, 60)
        self.terminal.process.send_signal.assert_called()


if __name__ == "__main__":
    test_main(0)
