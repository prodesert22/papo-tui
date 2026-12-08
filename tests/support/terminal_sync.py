"""Messages the test executable writes for the harness, taken out of its terminal output.

papo-tui-test, started with PAPO_TEST_SYNC=1 on a terminal, writes private OSC 7777 messages
made of a letter and numbers only, never remote text:

    ESC ] 7777 ; r ; lines ; columns BEL                 ready: the first screen can be drawn
    ESC ] 7777 ; b ; frame BEL                           a frame begins
    ESC ] 7777 ; e ; frame ; lines ; columns BEL         that frame was written whole
    ESC ] 7777 ; a ; id ; frame ; network ; local BEL    the input before marker id was handled
    ESC ] 7777 ; p ; network ; local BEL                 the work still running changed

network counts requests queued for the request budget or running, local the work of threads
and background tasks; the program reports either as zero only after a whole pass without it.

A message may end with ST (ESC \\) instead of BEL. The program papo-tui never writes them.
"""

import re
from collections import namedtuple

Message = namedtuple("Message", "kind values")

PREFIX = b"\x1b]7777;"
# The fields each kind carries, so a message with too few or too many is refused.
FIELDS = {b"r": 2, b"b": 1, b"e": 3, b"a": 4, b"p": 2}
# Longest message: a kind and four numbers of at most 20 digits, with separators.
LIMIT = len(PREFIX) + 2 + 4 * 21 + 2
MESSAGE = re.compile(rb"\x1b\]7777;([a-z])((?:;[0-9]{1,20})*)(?:\x07|\x1b\\)")
# The first input marker: U+F5A0. The program reads U+F5A0 + id, for id below MARKERS.
FIRST_MARKER = 0xF5A0
MARKERS = 64


class ProtocolError(AssertionError):
    """The program wrote something that starts like a message and is not one."""


class SyncParser:
    """Separate messages from the output, in whatever pieces the output arrives.

    feed() returns the output without messages, and the messages it held, in order. A message
    split across pieces is kept back until its end arrives, as is the start of output that
    could still become one; nothing else is held.
    """

    def __init__(self):
        self.tail = b""

    def feed(self, data):
        data = self.tail + data
        self.tail = b""
        visible, messages, position = [], [], 0
        while True:
            start = data.find(PREFIX, position)
            if start < 0:
                break
            visible.append(data[position:start])
            match = MESSAGE.match(data, start)
            if match is None:
                rest = data[start:]
                if len(rest) < LIMIT and re.fullmatch(
                    rb"\x1b\]7777;(?:[a-z](?:;[0-9]*)*\x1b?)?", rest
                ):
                    self.tail = rest  # Its end has not arrived yet.
                    return b"".join(visible), messages
                raise ProtocolError(f"Invalid synchronization message: {rest[:LIMIT]!r}")
            kind, fields = match[1], match[2]
            values = tuple(int(value) for value in fields.split(b";")[1:])
            if FIELDS.get(kind) != len(values):
                raise ProtocolError(f"Invalid synchronization message: {match[0]!r}")
            messages.append(Message(kind.decode(), values))
            position = match.end()
        rest = data[position:]
        # Keep the longest end of the output that is the start of a message prefix.
        for size in range(min(len(rest), len(PREFIX) - 1), 0, -1):
            if PREFIX.startswith(rest[-size:]):
                self.tail = rest[-size:]
                rest = rest[:-size]
                break
        visible.append(rest)
        return b"".join(visible), messages


def marker(identifier):
    """The character that asks the program to acknowledge the input sent before it."""
    if not 0 <= identifier < MARKERS:
        raise ValueError(identifier)
    return chr(FIRST_MARKER + identifier)
