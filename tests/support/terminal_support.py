"""Isolated POSIX/ConPTY transport and terminal protocol observers."""

from test_context import argument, servers, silent_timeouts, terminals
import os
import sys

if os.name != "nt":
    import fcntl
    import pty
    import termios
import base64
import collections
import os
import select
import signal
import re
import struct
import subprocess
import threading
import time
import tempfile

import pyte
from wcwidth import wcwidth

from terminal_keys import CTRL_J, encode_keys  # noqa: F401
from terminal_sync import MARKERS, ProtocolError, SyncParser, marker


BINARY = argument(0)


# What pyte reports for the fills of a server or Canais/DMs tab: the selected
# one (the "selected conversation" fill) and the keyboard cursor on one (the
# focus highlight). xterm-256color redefines colors 240 + role, in either palette;
# Kitty keeps the indexed xterm ones, dark and light.
TAB_SELECTED_BACKGROUNDS = {"b2b2b2", "262626", "ffd7af"}
TAB_CURSOR_BACKGROUNDS = {"d0d0d0", "875f00", "d7af5f"}
# The tabs above the conversation list, in Portuguese and English, and the
# unread dot one of them may carry after its name.
LIST_TABS = {"Canais", "Channels", "DMs"}
UNREAD_DOTS = "⦁•"
# The dot that the program draws here: macOS fonts have no ⦁ (theme_unread_dot).
UNREAD_DOT = "•" if sys.platform == "darwin" else "⦁"


class ObservedScreen(pyte.Screen):
    def __init__(self, *args):
        self.visible_cursor_rows = []
        super().__init__(*args)

    @property
    def display(self):
        """The screen text, with the server and Canais/DMs tabs written as markers.

        These tabs are blocks of fill, so the text alone cannot tell which one
        is selected. Their padding cells keep the columns the old markers had:
        the selected tab shows as [name] and a tab under the keyboard cursor as
        >name<, as the application still draws the server tabs on terminals
        with fewer than 256 colors. A tab that is neither keeps its bare name.
        Tests that need the real colors read ``buffer``."""
        lines = [self._render(self.buffer[y]) for y in range(self.lines)]
        if self.lines:
            lines[0] = self._tab_markers(0, lines[0])
        # The conversation list starts below the tab rows and the frame's edge.
        row = 2 if self.columns >= 80 else 3
        if row < self.lines:
            lines[row] = self._tab_markers(row, lines[row], LIST_TABS)
        return lines

    def _render(self, row):
        """pyte's own rendering, except for a lone half of a wide character: when the
        program overwrites the first half, the empty second half is left behind, and
        pyte's display then fails. It shows as a space, keeping the columns."""
        text, skip = [], False
        for x in range(self.columns):
            if skip:
                skip = False
                continue
            data = row[x].data
            if not data:
                text.append(" ")
                continue
            skip = wcwidth(data[0]) == 2
            text.append(data)
        return "".join(text)

    def _tab_markers(self, y, text, names=None):
        row = self.buffer[y]
        runs, start = [], None
        for x in range(self.columns + 1):
            background = row[x].bg if x < self.columns else None
            if background in TAB_SELECTED_BACKGROUNDS | TAB_CURSOR_BACKGROUNDS:
                if start is None or row[start].bg != background:
                    if start is not None:
                        runs.append((start, x - 1))
                    start = x
            elif start is not None:
                runs.append((start, x - 1))
                start = None
        cells = [row[x].data for x in range(self.columns)]
        if names:
            # The same fills mark other controls of this row; keep the tabs only.
            runs = [
                (first, last)
                for first, last in runs
                if "".join(cells[first + 1 : last]).strip(" " + UNREAD_DOTS) in names
            ]
            if not runs:
                return text
        selected = [run for run in runs if row[run[0]].bg in TAB_SELECTED_BACKGROUNDS]
        for first, last in runs:
            label = "".join(cells[first + 1 : last]).strip()
            if row[first].bg in TAB_SELECTED_BACKGROUNDS:
                opening, closing = "[", "]"
            elif label == "+ Adicionar":
                opening, closing = ">", "<"
            else:
                # The cursor on the selected tab hides its own fill.
                opening, closing = ("[", "]") if not selected else (">", "<")
            if cells[first] == " " and cells[last] == " " and first != last:
                cells[first], cells[last] = opening, closing
        shown, skip = [], False
        for x in range(self.columns):
            if skip:
                skip = False
                continue
            shown.append(cells[x])
            skip = bool(cells[x]) and wcwidth(cells[x][0]) == 2
        return "".join(shown) if shown else text

    def cursor_position(self, *args, **kwargs):
        super().cursor_position(*args, **kwargs)
        if not self.cursor.hidden:
            self.visible_cursor_rows.append(self.cursor.y)

    def restore_cursor(self):
        # pyte clamps DECRC to the scroll region even in absolute cursor mode.
        # Pixel transfers save/restore below it (for example, player controls).
        saved_row = (
            self.savepoints[-1].cursor.y
            if self.savepoints and not self.savepoints[-1].origin
            else None
        )
        super().restore_cursor()
        if saved_row is not None:
            self.cursor.y = max(0, min(self.lines - 1, saved_row))

    def scroll_up(self, count=1):
        saved_y = self.cursor.y
        self.cursor.y = self.margins.bottom if self.margins else self.lines - 1
        for _ in range(min(count or 1, self.lines)):
            self.index()
        self.cursor.y = saved_y

    def scroll_down(self, count=1):
        saved_y = self.cursor.y
        self.cursor.y = self.margins.top if self.margins else 0
        for _ in range(min(count or 1, self.lines)):
            self.reverse_index()
        self.cursor.y = saved_y


class TerminalStream(pyte.ByteStream):
    # ncurses uses SU/SD within DECSTBM when reflowing history. pyte's default
    # parser omits these standard controls; ignoring them loses visible lines.
    csi = dict(pyte.Stream.csi, S="scroll_up", T="scroll_down")
    events = pyte.Stream.events | {"scroll_up", "scroll_down"}

    def __init__(self, *args, ansi_charset=False, **kwargs):
        super().__init__(*args, **kwargs)
        self.ansi_charset = ansi_charset
        if ansi_charset:
            # ConPTY preserves DEC line drawing alongside UTF-8 text. pyte
            # otherwise ignores SCS in UTF-8 mode, showing `j` instead of ┘.
            self.use_utf8 = False

    def feed(self, data):
        # pyte does not consume APC strings such as Kitty graphics queries.
        # They are nonprinting, including when their opener or ST terminator
        # is split across reads. Retain at most one byte of a partial marker.
        data = getattr(self, "_apc_tail", b"") + data
        self._apc_tail = b""
        visible = []
        while data:
            inside = getattr(self, "_apc_open", False)
            marker = b"\x1b\\" if inside else b"\x1b_"
            end = data.find(marker)
            if end < 0:
                if data.endswith(b"\x1b"):
                    self._apc_tail = b"\x1b"
                    data = data[:-1]
                if not inside:
                    visible.append(data)
                break
            if not inside:
                visible.append(data[:end])
            self._apc_open = not inside
            data = data[end + len(marker) :]
        data = b"".join(visible)
        # pyte omits colon-form SGR used by xterm-direct terminfo. Normalize
        # equivalent color parameters, preserving CSI split across PTY reads.
        data = getattr(self, "_sgr_pending", b"") + data
        tail = re.search(rb"(?:\x1b\[[0-9:;]*|\x1b)$", data)
        self._sgr_pending = data[tail.start() :] if tail else b""
        if tail:
            data = data[: tail.start()]

        def normalize(match):
            parameters = re.sub(rb"(38|48):2::?", rb"\1;2;", match[1])
            return b"\x1b[" + parameters.replace(b":", b";") + b"m"

        data = re.sub(rb"\x1b\[([0-9:;]*)m", normalize, data)
        if self.ansi_charset:
            # Decode bytes incrementally without disabling the parser's SCS.
            pyte.Stream.feed(self, self.utf8_decoder.decode(data))
        else:
            super().feed(data)


def editor_region(terminal):
    """Locate editable rows; exclude input padding/borders, typing and footer."""
    column = 27 if terminal.screen.columns >= 80 else 2
    first = next(
        row
        for row in range(5, terminal.screen.lines - 4)
        if terminal.screen.buffer[row][column].data == ">"
    )
    return first, terminal.screen.lines - (6 if terminal.screen.lines >= 18 else 5)


def editor_column(terminal):
    """Text begins after the editor prompt; toolbar buttons sit on the right."""
    prompt = 27 if terminal.screen.columns >= 80 else 2
    return prompt + 2


# The footer carries the call buttons only in a build with the WebRTC stack.
VOICE_BUTTONS = ("[🔊]", "[🔇]", "[♪]", "[♪×]", "[🎤]", "[🎤×]", "[●]", "[●×]")


def voice_supported(terminal):
    """Report whether the running program was built with voice support."""
    screen = "\n".join(terminal.screen.display)
    return any(marker in screen for marker in VOICE_BUTTONS)


HYPERLINK_RUN = re.compile(
    rb"\x1b\[(\d+);(\d+)H\x1b\]8;id=([0-9a-f]+);([^\x1b\x07]*)\x1b\\(.*?)\x1b\]8;;\x1b\\", re.S
)


def hyperlink_runs(output):
    """Runs of cells written inside a terminal hyperlink (OSC 8), in output order.

    Each is (row, column, id, address, text) with zero-based screen cells; the
    text is what was written there, without its attribute sequences.
    """
    runs = []
    for row, column, link, address, body in HYPERLINK_RUN.findall(bytes(output)):
        text = re.sub(rb"\x1b\[[0-9;:]*[A-Za-z]|\x1b\(.|[\x0e\x0f]", b"", body)
        runs.append(
            (int(row) - 1, int(column) - 1, link.decode(), address.decode(), text.decode("utf-8"))
        )
    return runs


# The program writes a redraw in pieces, top rows first. A read that stopped the moment its
# time was up could leave the screen halfway through one, with new rows above old ones: a
# layout that never existed, on which a test would then read or click. A read therefore ends
# only when output has paused for FRAME_PAUSE, so the screen is inspected between redraws.
# ConPTY forwards a redraw in frames of its own, further apart. Output that never pauses,
# such as a playing video, extends a read by FRAME_LIMIT at most.
FRAME_PAUSE = 0.05 if os.name == "nt" else 0.02
FRAME_LIMIT = 0.3
# How ncurses clears the screen, by terminal type: at once, or from the top-left corner on.
CLEARED = re.compile(rb"\x1b\[2J|\x1b\[H\x1b\[J")
# How long the synchronized harness waits for the program before the test fails: for the
# acknowledgement of input, the first screen, or the program to settle. They bound a hang, not
# a wait: a test goes on the moment the program answers.
SYNC_LIMIT = 20
# Keys that end inside an escape sequence: a marker after them would become part of it.
INCOMPLETE_ESCAPE = re.compile(r"\x1b(?:\[[0-9;:<=>?]*|O|\][^\x07\x1b]*|P[^\x1b]*)$")


def synchronized_binary(path=None):
    """Whether the program speaks the harness's synchronization: only the test executable does."""
    return os.path.basename(path or BINARY).lower() in ("papo-tui-test", "papo-tui-test.exe")


def withheld():
    """How many requests the fixtures of this test keep waiting on purpose right now."""
    return sum(server.withheld for server in servers)


class PtyReader:
    """Reads the program's output the moment it is written, on a thread of its own.

    A terminal read only inside read() made the program wait whenever the pseudo-terminal's
    buffer filled, delaying its input, network and timers by however long the test spent
    elsewhere. Chunks wait here with their arrival time until read() hands them to the screen,
    so the screen still changes only inside read().
    """

    def __init__(self, descriptor):
        self.descriptor = descriptor
        self.chunks = collections.deque()
        self.arrived = threading.Condition()
        self.ended = False
        self._wake = os.pipe()
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.thread.start()

    def _run(self):
        while True:
            ready, _, _ = select.select([self.descriptor, self._wake[0]], [], [])
            if self._wake[0] in ready:
                data = b""
            else:
                try:
                    data = os.read(self.descriptor, 65536)
                except OSError:
                    data = b""
            with self.arrived:
                if data:
                    self.chunks.append((time.monotonic(), data))
                else:
                    self.ended = True
                self.arrived.notify_all()
            if not data:
                return

    def take(self, timeout):
        """What arrived since the last call, waiting up to timeout seconds for something."""
        with self.arrived:
            if not self.chunks and not self.ended and timeout > 0:
                self.arrived.wait(timeout)
            chunks = list(self.chunks)
            self.chunks.clear()
            return chunks

    def stop(self):
        os.write(self._wake[1], b"x")
        self.thread.join(5)
        for descriptor in self._wake:
            os.close(descriptor)


def wait_for_screen(terminal, predicate, description, seconds=5):
    """Observe a postcondition; sending input is not a rendering barrier."""
    deadline = time.monotonic() + seconds
    while True:
        try:
            if predicate():
                return
        except StopIteration:
            # An incremental repaint may temporarily omit the editor prompt.
            pass
        if time.monotonic() >= deadline:
            raise AssertionError(description + "\n" + "\n".join(terminal.screen.display))
        terminal.read(0.03)


# The flags of each field, by name: fields reuse the same bit values.
TERMINAL_FLAGS = (
    "IGNBRK BRKINT IGNPAR PARMRK INPCK ISTRIP INLCR IGNCR ICRNL IXON IXANY IXOFF IMAXBEL IUTF8",
    "OPOST ONLCR OCRNL ONOCR ONLRET OFILL OFDEL OXTABS",
    "CSTOPB CREAD PARENB PARODD HUPCL CLOCAL CRTSCTS",
    "ISIG ICANON ECHO ECHOE ECHOK ECHONL NOFLSH TOSTOP ECHOCTL ECHOPRT ECHOKE FLUSHO PENDIN "
    "IEXTEN EXTPROC",
)


def terminal_modes_changed(before, after):
    """Which terminal attributes the program left changed: flag bits, speeds and control
    characters, for a failure that would otherwise only say False."""
    changes = []
    for index, name in enumerate(("iflag", "oflag", "cflag", "lflag")):
        added, removed = after[index] & ~before[index], before[index] & ~after[index]
        if not (added or removed):
            continue
        bits = sorted(
            ("+" if added & value else "-") + flag
            for flag in TERMINAL_FLAGS[index].split()
            if (value := getattr(termios, flag, 0)) and (added | removed) & value
        )
        changes.append(f"{name}: {before[index]:#x} -> {after[index]:#x} {' '.join(bits)}")
    for index, name in ((4, "ispeed"), (5, "ospeed")):
        if before[index] != after[index]:
            changes.append(f"{name}: {before[index]} -> {after[index]}")
    for position, (old, new) in enumerate(zip(before[6], after[6])):
        if old != new:
            changes.append(f"cc[{position}]: {old!r} -> {new!r}")
    return "Terminal modes left changed: " + ("; ".join(changes) or "none")


class PosixTerminal:
    def __init__(
        self,
        arguments=(),
        *,
        terminal_type="xterm-256color",
        environment=None,
        allow_local_http=True,
        unset_environment=(),
        erase_char=None,
        sync=None,
    ):
        # The test executable confirms input, frames and finished work; papo-tui, installed
        # packages and older binaries do not, and run with sync=False, observed by silence.
        self.sync = synchronized_binary() if sync is None else sync
        self.master, self.slave = pty.openpty()
        self.original = termios.tcgetattr(self.slave)
        if erase_char is not None:
            attributes = termios.tcgetattr(self.slave)
            attributes[6][termios.VERASE] = bytes([erase_char])
            termios.tcsetattr(self.slave, termios.TCSANOW, attributes)
            self.original = termios.tcgetattr(self.slave)
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", 24, 80, 0, 0))
        env = dict(os.environ, TERM=terminal_type, LANG="C.UTF-8", LC_ALL="C.UTF-8")
        for key in (
            *unset_environment,
            "TERM_PROGRAM",
            "LC_TERMINAL",
            "KITTY_PID",
            "KITTY_WINDOW_ID",
            "KONSOLE_VERSION",
            "VTE_VERSION",
            "GHOSTTY_BIN_DIR",
            "WEZTERM_EXECUTABLE",
            "TMUX",
            "TMUX_PANE",
            "STY",
            # A clicked notification raises the terminal through these; tests
            # must never focus windows of the session running them.
            "XDG_CURRENT_DESKTOP",
            "SWAYSOCK",
            "I3SOCK",
            "HYPRLAND_INSTANCE_SIGNATURE",
            "KONSOLE_DBUS_SERVICE",
            "KONSOLE_DBUS_WINDOW",
            "KONSOLE_DBUS_SESSION",
            "WEZTERM_PANE",
            "WEZTERM_EXECUTABLE_DIR",
            "WINDOWID",
            "COLORTERM",
            "HTTP_PROXY",
            "HTTPS_PROXY",
            "ALL_PROXY",
            "http_proxy",
            "https_proxy",
            "all_proxy",
        ):
            env.pop(key, None)
        env["NO_PROXY"] = "127.0.0.1,localhost,::1"
        # Existing PTY suites must never open the user's personal wallet.
        env["DBUS_SESSION_BUS_ADDRESS"] = "unix:path=/nonexistent/papo-test-bus"
        # No suite asks GitHub for releases unless it serves the answer itself.
        env["PAPO_UPDATE_CHECK"] = "0"
        self.configuration = tempfile.TemporaryDirectory(prefix="papo-terminal-config-")
        # PulseAudio may create its own runtime directory. Keep it outside the
        # media fixture directory whose cleanup is verified by player tests.
        env["PULSE_RUNTIME_PATH"] = os.path.join(self.configuration.name, "pulse")
        os.makedirs(env["PULSE_RUNTIME_PATH"], mode=0o700)
        env["PULSE_SERVER"] = "unix:/nonexistent/papo-test-pulse"
        env["XDG_CONFIG_HOME"] = self.configuration.name
        env["XDG_STATE_HOME"] = os.path.join(self.configuration.name, "state")
        env["XDG_CACHE_HOME"] = os.path.join(self.configuration.name, "cache")
        env.pop("PAPO_TEST_SYNC", None)
        if self.sync:
            env["PAPO_TEST_SYNC"] = "1"
        env.update(environment or {})
        # Never change the personal desktop clipboard from synthetic PTY tests.
        if not environment or "WAYLAND_DISPLAY" not in environment:
            env["WAYLAND_DISPLAY"] = ""
        if not environment or "DISPLAY" not in environment:
            env["DISPLAY"] = ""
        if sys.platform == "darwin":
            # Nor the Mac's pasteboard: these stand-ins fail, so copying falls back to the
            # terminal sequence and reading reports an error, as with no Wayland or X11 display.
            stand_ins = os.path.join(self.configuration.name, "pasteboard")
            os.makedirs(stand_ins, exist_ok=True)
            for name in ("pbcopy", "pbpaste", "osascript"):
                path = os.path.join(stand_ins, name)
                with open(path, "w", encoding="utf-8") as script:
                    script.write("#!/bin/sh\nexit 1\n")
                os.chmod(path, 0o755)
            env["PATH"] = stand_ins + os.pathsep + env.get("PATH", "")
        command = [BINARY, *arguments]
        if allow_local_http and "--allow-local-http" not in arguments:
            command.append("--allow-local-http")
        self.process = subprocess.Popen(
            command,
            stdin=self.slave,
            stdout=self.slave,
            stderr=self.slave,
            env=env,
            start_new_session=True,
        )
        self.output = bytearray()
        # (monotonic time, output length) after each PTY read, for timing
        # assertions that must not depend on when a wait loop polls.
        self.arrivals = []
        self._closed = False
        terminals.append(self)
        self.screen = ObservedScreen(80, 24)
        self.stream = TerminalStream(self.screen)
        self._start_observing()
        if self.sync:
            self.wait_first_screen()
        else:
            self.read(0.15)
            self.wait_first_screen()

    def _start_observing(self):
        """Read the program's output from now on, and what it says if synchronized."""
        self._parser = SyncParser() if self.sync else None
        self._ready = None  # (lines, columns) once the program said it can draw
        self._frame_open = None  # the frame being written, if any
        self._frame = 0  # the last frame written whole, and its size
        self._frame_size = None
        self._pending = None  # (network, local) work the program still runs, as it last said
        self._sent = collections.deque()  # markers not acknowledged yet, oldest first
        self._next_marker = 0
        self._acknowledged = None
        self._messages = collections.deque(maxlen=12)
        self.reader = PtyReader(self.master)

    def wait_first_screen(self, seconds=5):
        """Wait until the program has drawn something, or ended.

        ncurses sets the terminal up, which is output too, before the program draws its
        first screen. A test that went on from there looked for its first step on an empty
        screen, and a resize sent then was lost. read() shows that screen whole, since it
        returns only when output has paused. Synchronized, the program says when its first
        frame is whole, and the wait goes on until it settles.
        """
        if self.sync:
            self._await(
                lambda: self._ready is not None and self._frame >= 1,
                "The program did not report its first frame; is it papo-tui-test, started "
                "with PAPO_TEST_SYNC=1 on a terminal?",
            )
            self.settle()
            return
        deadline = time.monotonic() + seconds
        while not any(line.strip() for line in self.screen.display):
            if self.process.poll() is not None:
                return
            if time.monotonic() >= deadline:
                raise AssertionError(
                    f"The program drew nothing in {seconds} s; its output was "
                    f"{bytes(self.output[-300:])!r}"
                )
            self.read(0.03)

    def read(self, seconds=0.1):
        """Show the screen what the program writes for seconds, then until it settles.

        Synchronized, it settles when every input sent was handled, its last frame is whole
        and the operations it started have finished, except answers a fixture keeps back on
        purpose. Otherwise it is only a guess: until its output pauses.
        """
        if self.sync:
            self._receive(seconds, 0)
            self.settle()
        else:
            self._receive(seconds, FRAME_PAUSE)

    def settle(self, seconds=None):
        """Wait until the program has handled all input sent, written its last frame whole and
        finished what it started, except answers a fixture keeps back on purpose."""
        if self.sync:
            seconds = SYNC_LIMIT if seconds is None else seconds
            self._await(self._settled, f"The program did not settle in {seconds} s", seconds)

    def _settled(self):
        return (
            self._ready is not None
            and self._frame_open is None
            and not self._sent
            and self._pending is not None
            and self._pending[1] == 0
            and self._pending[0] <= withheld()
        )

    def _await(self, condition, problem, seconds=None):
        """Take the program's output until condition holds; fail with its state after seconds,
        SYNC_LIMIT by default. A program that ended has nothing more to say, and the wait ends
        with it."""
        deadline = time.monotonic() + (SYNC_LIMIT if seconds is None else seconds)
        while not condition():
            if self.process.poll() is not None:
                while self._pump(0.05):
                    pass
                self._sent.clear()  # It ended before reading them.
                return
            now = time.monotonic()
            if now >= deadline:
                raise AssertionError(self.diagnostics(problem))
            # Fixtures release answers without output, so look again at least every 50 ms.
            self._pump(min(0.05, deadline - now))

    def diagnostics(self, problem):
        """problem, with what the program last said, what it wrote and its screen."""
        return (
            f"{problem}: markers waiting {list(self._sent)}, last acknowledged "
            f"{self._acknowledged}, frame open {self._frame_open}, last frame {self._frame} "
            f"at {self._frame_size}, pending {self._pending}, withheld {withheld()}, "
            f"exit {self.process.poll()}\nlast messages {list(self._messages)}\n"
            f"output tail {bytes(self.output[-300:])!r}\n" + "\n".join(self.screen.display)
        )

    def _pump(self, timeout):
        """Hand the screen what arrived, waiting up to timeout for something. True if it did."""
        chunks = self.reader.take(max(0.0, timeout))
        for arrived, data in chunks:
            messages = ()
            if self._parser is not None:
                data, messages = self._parser.feed(data)
            if data:
                self.output.extend(data)
                self.arrivals.append((arrived, len(self.output)))
                self.stream.feed(data)
            for message in messages:
                self._observe(message)
        return bool(chunks)

    def _observe(self, message):
        kind, values = message
        self._messages.append(message)
        if kind == "r":
            self._ready = values
        elif kind == "b":
            if self._frame_open is not None:
                raise ProtocolError(self.diagnostics(f"Frame {values[0]} began inside another"))
            self._frame_open = values[0]
        elif kind == "e":
            if self._frame_open != values[0]:
                raise ProtocolError(self.diagnostics(f"Frame {values[0]} ended unopened"))
            self._frame_open, self._frame, self._frame_size = None, values[0], values[1:]
        elif kind == "a":
            identifier, _, network, local = values
            expected = self._sent[0] if self._sent else None
            if identifier != expected or self._frame_open is not None:
                raise ProtocolError(
                    self.diagnostics(f"Marker {identifier} acknowledged, expected {expected}")
                )
            self._sent.popleft()
            self._acknowledged, self._pending = identifier, (network, local)
        elif kind == "p":
            self._pending = values

    def poll(self, seconds):
        """Show the screen what the program writes for seconds and stop there, even halfway
        through a redraw. It is for measuring output while it flows; tests read()."""
        self._receive(seconds, 0)

    def _receive(self, seconds, pause):
        deadline = time.monotonic() + seconds
        latest = float("-inf")
        while True:
            # It ends when its time is up and output has paused, or at the limit.
            end = max(deadline, min(latest + pause, deadline + FRAME_LIMIT))
            now = time.monotonic()
            if now >= end:
                return
            if self._pump(end - now):
                latest = time.monotonic()

    def arrival(self, index):
        """Monotonic time when output byte index was read from the PTY."""
        for arrived, end in self.arrivals:
            if index < end:
                return arrived
        raise IndexError(index)

    def send(self, value):
        """Type value, then read(). Synchronized, a marker follows the keys, and the program
        acknowledges it once everything before it was handled and its frame written; inside
        a paste or after an unfinished escape sequence, where a marker would change the input,
        none is sent."""
        keys, self._pasting = encode_keys(value, getattr(self, "_pasting", False))
        identifier = None
        if self.sync and not self._pasting and not INCOMPLETE_ESCAPE.search(keys):
            identifier = self._mark()
            keys += marker(identifier)
        os.write(self.master, keys.encode())
        if identifier is not None:
            self._await(lambda: identifier not in self._sent, f"Marker {identifier} unanswered")
        self.read()

    def send_raw(self, value):
        """Type value without a marker and observe by silence, for tests of timing itself:
        a lone Esc, sequences in pieces, input while the program is blocked."""
        keys, self._pasting = encode_keys(value, getattr(self, "_pasting", False))
        os.write(self.master, keys.encode())
        self._receive(0.1, FRAME_PAUSE)

    def _mark(self):
        identifier = self._next_marker
        if identifier in self._sent:
            raise AssertionError(self.diagnostics(f"{MARKERS} markers wait for an answer"))
        self._next_marker = (identifier + 1) % MARKERS
        self._sent.append(identifier)
        return identifier

    def resize(self, rows, cols):
        if self.sync:
            # ncurses may read the marker that follows the signal before it handles the signal:
            # the frame at the new size then comes after the acknowledgement, never before.
            changed = (rows, cols) != (self.screen.lines, self.screen.columns)
            self.screen.resize(lines=rows, columns=cols)
            fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
            self.process.send_signal(signal.SIGWINCH)
            identifier = self._mark()
            os.write(self.master, marker(identifier).encode())
            self._await(lambda: identifier not in self._sent, f"Resize marker {identifier}")
            if changed:
                self._await(
                    lambda: self._frame_open is None and self._frame_size == (rows, cols),
                    f"No frame at {rows}x{cols}",
                )
            self.settle()
            return
        changed = (rows, cols) != (self.screen.lines, self.screen.columns)
        self.screen.resize(lines=rows, columns=cols)
        sent = len(self.output)
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", rows, cols, 0, 0))
        self.process.send_signal(signal.SIGWINCH)
        self.read()
        # The program redraws once it handles the signal, later on a busy machine. Until then
        # the screen holds the old layout, where a test would measure rows or aim a click.
        # ncurses clears the screen before it draws at a new size.
        deadline = time.monotonic() + 3
        while (
            changed
            and not CLEARED.search(self.output, sent)
            and self.process.poll() is None
            and time.monotonic() < deadline
        ):
            began = time.monotonic()
            self.read(0.03)
            if time.monotonic() - began < 0.01:
                break  # Reads are deferred, as the synchronization scenarios do: no way to wait.
        else:
            if changed and not CLEARED.search(self.output, sent) and self.process.poll() is None:
                silent_timeouts.append("resize")

    def copies(self):
        """Texts the program copied, oldest first: here, its OSC 52 sequences."""
        return [
            base64.b64decode(value).decode()
            for value in re.findall(rb"\x1b\]52;c;([A-Za-z0-9+/=]*)\x07", self.output)
        ]

    def wait_text(self, text):
        deadline = time.monotonic() + 5
        while text.encode() not in self.output and time.monotonic() < deadline:
            self.read()
        if text.encode() not in self.output:
            raise AssertionError(
                f"Texto esperado ausente: {text}; fim da saída={bytes(self.output[-1000:])!r}"
            )

    def click(self, row, column):
        # SGR mouse reports, parsed by ncurses rather than by application code.
        self.send(f"\x1b[<0;{column + 1};{row + 1}M\x1b[<0;{column + 1};{row + 1}m")

    def wait_cursor(self, row, column, seconds=3):
        expected = (row, column)
        deadline = time.monotonic() + seconds
        while (
            self.screen.cursor.y,
            self.screen.cursor.x,
        ) != expected and time.monotonic() < deadline:
            self.read(0.03)
        return self.screen.cursor.y, self.screen.cursor.x

    def return_to_account(self):
        """Explicitly return with Ctrl+T for tests of account-only controls."""
        deadline = time.monotonic() + 5
        while time.monotonic() < deadline:
            display = "\n".join(self.screen.display)
            if "+ Adicionar" in display and ("Foco:" in display or "[Conversa]" in display):
                self.send("\x14")
                deadline = time.monotonic() + 5
                while (
                    "[Canais]" not in "\n".join(self.screen.display) and time.monotonic() < deadline
                ):
                    self.read(0.03)
                if "[Canais]" not in "\n".join(self.screen.display):
                    raise AssertionError("Ctrl+T did not return to the account screen")
                return
            self.read(0.03)
        raise AssertionError("Expected an authenticated account or channel screen")

    def close(self, signal_number=None, exit_key="\x11"):
        if self._closed:
            return self._restored
        self._screen_before_close = list(self.screen.display)
        if self.process.poll() is None:
            if signal_number is not None:
                self.process.send_signal(signal_number)
            elif self.sync:
                # The program leaves before it could acknowledge a marker.
                os.write(self.master, encode_keys(exit_key)[0].encode())
            else:
                self.send(exit_key)
            try:
                # Keep acting as the terminal while the client finishes a
                # pending image transfer; an unread PTY can block its exit.
                deadline = time.monotonic() + 5
                while self.process.poll() is None and time.monotonic() < deadline:
                    self.poll(0.03)
                self.process.wait(timeout=max(0.01, deadline - time.monotonic()))
            except subprocess.TimeoutExpired:
                self.process.kill()
                self.process.wait(timeout=5)
                raise
        self._receive(0.1, FRAME_PAUSE)
        after = termios.tcgetattr(self.slave)
        restored = after == self.original
        if not restored:
            print(terminal_modes_changed(self.original, after), file=sys.stderr)
        self.reader.stop()
        os.close(self.master)
        os.close(self.slave)
        self.configuration.cleanup()
        self._closed = True
        self._restored = restored
        return restored


# DEC line drawing as a screen line holds it: the POSIX stream ignores character set switches and
# keeps the ASCII letters, while ConPTY's output reaches pyte as box drawing characters.
VERTICAL = "│" if os.name == "nt" else "x"
HORIZONTAL = "─" if os.name == "nt" else "q"

if os.name == "nt":
    from terminal_windows import WindowsTerminal

    class Terminal(WindowsTerminal, PosixTerminal):
        pass
else:
    Terminal = PosixTerminal
