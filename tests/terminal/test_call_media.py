"""PTY/protocol evidence for shared-screen thumbnails; not real-emulator visual inspection.

PAPO_VOICE_FAKE_MEDIA makes the call connect without WebRTC and gives each
subscribed screen synthetic frames; the decoding path is covered by
voice-video-integration.
"""

from test_context import protocols

from test_context import main as test_main

import json
import re
import tempfile
import time
import unittest
from pathlib import Path

# This import consumes the binary and ffmpeg arguments, as in the media suite.
import terminal_media as media
from history_mock import VOICE, uuid
from realtime_mock import RealtimeMock

SELF = uuid(1)
SHARERS = (uuid(21), uuid(22))
LISTENER = uuid(23)


class CallMedia(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        media.MediaTerminal.setUpClass()

    @classmethod
    def tearDownClass(cls):
        media.MediaTerminal.tearDownClass()

    def screen(self, t):
        return "\n".join(t.screen.display)

    def wait(self, t, text, seconds=8):
        self.settled(t, lambda: text in self.screen(t), seconds)

    def settled(self, t, predicate, seconds=8):
        deadline = time.monotonic() + seconds
        while not predicate() and time.monotonic() < deadline:
            t.read(0.03)
        self.assertTrue(predicate(), self.screen(t))

    def tracks(self, server, kind="screen"):
        return [
            (e["type"], e.get("publisher_id"))
            for e in server.ws_messages
            if e.get("type") in ("track_subscribe", "track_unsubscribe") and e.get("kind") == kind
        ]

    def assert_one_at_a_time(self, server, kinds=("screen", "screen_audio")):
        for kind in kinds:
            subscribed = None
            for change, publisher in self.tracks(server, kind):
                if change == "track_subscribe":
                    self.assertIsNone(subscribed, self.tracks(server, kind))
                    subscribed = publisher
                elif publisher == subscribed:
                    subscribed = None
        for event in server.ws_messages:
            if event.get("type", "").startswith("track_"):
                self.assertIn(event.get("kind"), ("screen", "screen_audio"))
                self.assertNotEqual(event.get("publisher_id"), SELF)

    def open(
        self, helper, server, protocol, size=(40, 220), mode=None, audio=None, extra=None, peer=None
    ):
        """Join the voice call with two members sharing and show its call view."""
        # The call connects here, and its sounds go to the null output,
        # recorded in this log: a host without a sound card would otherwise
        # write its audio library's errors over the screen.
        sounds = tempfile.TemporaryDirectory(prefix="papo-call-sounds-")
        self.addCleanup(sounds.cleanup)
        environment = dict(
            {"PAPO_VOICE_FAKE_MEDIA": "1", "PAPO_SOUND_LOG": str(Path(sounds.name) / "sounds.log")},
            **(extra or {}),
        )
        if mode:
            directory = tempfile.TemporaryDirectory(prefix="papo-call-media-")
            self.addCleanup(directory.cleanup)
            config = Path(directory.name) / "papo-tui/config.json"
            config.parent.mkdir()
            # Version 4 is strict: every field of that version must be present.
            config.write_text(
                json.dumps(
                    dict(
                        version=4,
                        profiles=[],
                        selected_profile=None,
                        requests_per_second=10,
                        request_burst=25,
                        desktop_notifications=False,
                        notification_preview=False,
                        app_mode=mode,
                    )
                )
            )
            config.chmod(0o600)
            environment["XDG_CONFIG_HOME"] = directory.name
        graphical = protocol in ("kitty", "sixel", "iterm2")
        t = helper.open(
            server,
            sixel=graphical,
            protocol=protocol if graphical else None,
            environment=environment,
            size=size,
        )
        self.wait(t, "Tempo real conectado")
        server.emit(
            dict(
                type="presence_sync",
                members=[
                    dict(user_id=m, status="online", status_message="", user_voice=[VOICE])
                    for m in (*SHARERS, LISTENER)
                ],
            )
        )
        row = next(y for y, line in enumerate(t.screen.display) if "♪ voz" in line[:25])
        t.click(row, 5)
        self.settled(t, lambda: any(e.get("type") == "voice_join" for e in server.ws_messages))
        server.emit(
            dict(
                type="voice_joined",
                channel_id=VOICE,
                # papo-backend#57 names the entry into the call.
                **({} if peer is None else dict(peer_id=peer)),
                active_speakers=[],
                members=[
                    dict(
                        dict(
                            user_id=m, muted=m == SELF, camera_on=False, screen_sharing=m in SHARERS
                        ),
                        # Servers that route screen audio report it for everyone.
                        **({} if audio is None else dict(screen_audio=bool(audio.get(m)))),
                    )
                    for m in (SELF, *SHARERS, LISTENER)
                ],
            )
        )
        self.wait(t, "[Sair da chamada]")
        t.click(row, 5)
        self.wait(t, "♪ voz · Chamada")
        return t

    def thumbnail_placements(self, t):
        """Live Kitty placements in the history area, beyond the small avatars."""
        stream, current = t.stream, {}
        for header, position in zip(stream.placements, stream.placement_positions):
            current[(int(header[b"i"]), int(header[b"p"]))] = (header, *position)
        found = []
        for key, (header, y, x) in current.items():
            columns = int(header.get(b"c", b"0")) or (int(header[b"w"]) + 7) // 8
            rows = int(header.get(b"r", b"0")) or (int(header[b"h"]) + 15) // 16
            if key in stream.live_placements and y >= 5 and x >= 27 and columns > 8:
                found.append((y, x, rows, columns))
        return found

    def row(self, t, y):
        """Row y by column: a wide character's second cell is a space."""
        return "".join(t.screen.buffer[y][x].data or " " for x in range(t.screen.columns))

    def uncovered(self, t, placements):
        """Every cell under a placed picture is blank: no panel was painted there."""
        for y, x, rows, columns in placements:
            for row in range(y, min(y + rows, t.screen.lines)):
                if self.row(t, row)[x : x + columns].strip():
                    return False
        return True

    def card(self, t, title="Perfil do membro"):
        """A titled panel's rectangle: top, left, bottom, right (inclusive)."""
        top = next(y for y in range(t.screen.lines) if title in self.row(t, y)) - 1
        start = self.row(t, top + 1).index(title)
        left = self.row(t, top).rfind("l", 0, start)
        right = self.row(t, top).index("k", start)
        bottom = next(
            y for y in range(top + 1, t.screen.lines) if self.row(t, y)[left] in ("m", "\u2514")
        )
        return top, left, bottom, right

    def coloured_cells(self, t, left=27, top=5, bottom=None):
        bottom = bottom or len(t.screen.display) - 8
        cells = 0
        for y in range(top, bottom):
            for x in range(left, len(t.screen.display[y]) - 2):
                if t.screen.buffer[y][x].bg not in ("default", "000000"):
                    cells += 1
        return cells

    def open_profile(self, t):
        """Right-click the listener's tile; its card lies over part of the grid."""
        row = next(y for y in range(t.screen.lines) if "Autor 7" in self.row(t, y)[27:])
        column = self.row(t, row).index("Autor 7", 27)
        t.send(f"\x1b[<2;{column + 1};{row + 1}M\x1b[<2;{column + 1};{row + 1}m")
        self.wait(t, "Perfil do membro")
        return self.card(t)

    def test_thumbnails_are_captured_one_at_a_time_and_stay_outside_panels(self):
        for protocol in protocols("kitty", "sixel", "iterm2", "chafa", "light"):
            with self.subTest(protocol=protocol), RealtimeMock() as server:
                helper = media.MediaTerminal()
                helper.include_icons = True
                mode = "light" if protocol == "light" else None
                t = self.open(helper, server, protocol, mode=mode)
                try:
                    # Each screen is captured in turn; yours and the listener's never.
                    self.settled(t, lambda: len(self.tracks(server)) >= 4)
                    self.assertEqual(
                        self.tracks(server)[:4],
                        [
                            ("track_subscribe", SHARERS[0]),
                            ("track_unsubscribe", SHARERS[0]),
                            ("track_subscribe", SHARERS[1]),
                            ("track_unsubscribe", SHARERS[1]),
                        ],
                    )
                    if protocol == "kitty":
                        self.settled(t, lambda: len(self.thumbnail_placements(t)) >= 2)
                    elif protocol in ("sixel", "iterm2"):
                        self.settled(
                            t,
                            lambda: (
                                sum(y >= 5 and x >= 27 for y, x in t.stream.frame_positions) >= 2
                            ),
                        )
                    else:
                        self.settled(t, lambda: self.coloured_cells(t) > 40)
                    # A member's card lies over part of the grid: the thumbnails
                    # it covers are cut and the others stay.
                    frames = len(t.stream.frame_positions)
                    top, left, bottom, right = self.open_profile(t)

                    def inside(y, x):
                        return top <= y <= bottom and left <= x <= right

                    if protocol == "kitty":
                        self.settled(
                            t,
                            lambda: (
                                self.thumbnail_placements(t)
                                and self.uncovered(t, self.thumbnail_placements(t))
                            ),
                        )
                    elif protocol in ("sixel", "iterm2"):
                        t.read(1.0)
                        self.assertFalse(
                            any(inside(y, x) for y, x in t.stream.frame_positions[frames:]),
                            (t.stream.frame_positions[frames:], (top, left, bottom, right)),
                        )
                    else:
                        self.settled(t, lambda: self.coloured_cells(t) > 20)
                    t.resize(36, 200)
                    self.wait(t, "Perfil do membro")
                    if protocol == "kitty":
                        self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                    t.send("\x1b")
                    self.settled(t, lambda: "Perfil do membro" not in self.screen(t))
                    # The notification center covers the grid: nothing shows under it.
                    t.send("\x04")
                    self.wait(t, "Notificações")
                    if protocol == "kitty":
                        self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                    t.send("\x1b")
                    self.settled(t, lambda: "Notificações" not in self.screen(t))
                    self.wait(t, "♪ voz · Chamada")
                    if protocol == "kitty":
                        self.settled(t, lambda: len(self.thumbnail_placements(t)) >= 2)
                    elif protocol in ("chafa", "light"):
                        self.settled(t, lambda: self.coloured_cells(t) > 40)
                    self.assert_one_at_a_time(server)
                    self.assertFalse(
                        any(e.get("type") == "voice_leave" for e in server.ws_messages)
                    )
                finally:
                    self.assertTrue(t.close())
                    helper.doCleanups()
                    helper.tearDown()

    def live_changes(self, t, protocol):
        """A fingerprint of the live picture that changes with each frame."""
        if protocol == "kitty":
            return tuple(sorted(self.thumbnail_placements(t))), tuple(
                int(h[b"i"]) for h in t.stream.placements[-2:]
            )
        if protocol in ("sixel", "iterm2"):
            return len(t.stream.frame_positions)
        return tuple(
            next(
                (x for x in range(27, t.screen.columns) if t.screen.buffer[y][x].bg == "ffffff"), -1
            )
            for y in (8, 12)
        )

    def assert_updates(self, t, protocol, seconds=4):
        before = self.live_changes(t, protocol)
        self.settled(t, lambda: self.live_changes(t, protocol) != before, seconds)

    def assert_frozen(self, t, protocol):
        # The picture is drawn once more, cut around the panel; then nothing.
        deadline, last, quiet = time.monotonic() + 4, None, time.monotonic()
        while time.monotonic() < deadline and time.monotonic() - quiet < 0.4:
            if self.live_changes(t, protocol) != last:
                last, quiet = self.live_changes(t, protocol), time.monotonic()
            t.read(0.05)
        before = self.live_changes(t, protocol)
        t.read(1.2)
        self.assertEqual(self.live_changes(t, protocol), before, self.screen(t))

    def test_a_live_screen_in_a_large_window_is_enlarged_by_the_terminal(self):
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            helper.include_icons = True
            # 330x150 cells of 8x16 pixels: an area larger than a 1080p frame.
            t = self.open(helper, server, "kitty", size=(150, 330))
            try:
                self.settled(t, lambda: len(self.tracks(server)) >= 4)
                t.send("\r")
                self.wait(t, "1/2")
                self.assert_updates(t, "kitty")
                stream = t.stream

                def live():
                    """The placement of the live picture: the largest one on screen."""
                    current = {}
                    for header, position in zip(stream.placements, stream.placement_positions):
                        current[(int(header[b"i"]), int(header[b"p"]))] = (header, *position)
                    shown = [v for k, v in current.items() if k in stream.live_placements]
                    return max(shown, key=lambda v: int(v[0][b"c"]) * int(v[0][b"r"]))

                header, _, _ = live()
                columns, rows = int(header[b"c"]), int(header[b"r"])
                self.assertGreater(columns * 8, 1920)
                raster = next(
                    h for h, _ in reversed(stream.kitty_frames) if int(h[b"i"]) == int(header[b"i"])
                )
                width, height = int(raster[b"s"]), int(raster[b"v"])
                # The frame goes as it is, no larger than what is sent in a
                # call, and the terminal spreads all of it over the area.
                self.assertLessEqual((width, height), (1920, 1080))
                self.assertLessEqual(height, 1080)
                self.assertLess(width * height, columns * 8 * rows * 16)
                self.assertEqual((int(header[b"w"]), int(header[b"h"])), (width, height))
                self.assertAlmostEqual(width / height, columns * 8 / (rows * 16), delta=0.02)
                # A panel over it: the picture stops, cut around the panel in
                # pieces that the terminal enlarges as well.
                t.send("\x04")
                self.wait(t, "Notificações")
                self.settled(t, lambda: len(self.thumbnail_placements(t)) > 1)
                self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                top, left, bottom, right = self.card(t, "Notificações")
                pieces = self.thumbnail_placements(t)
                for y, x, piece_rows, piece_columns in pieces:
                    self.assertFalse(
                        y <= bottom
                        and y + piece_rows > top
                        and x <= right
                        and x + piece_columns > left,
                        (pieces, (top, left, bottom, right)),
                    )
                # Together they are the area less what the panel covers.
                covered = (bottom - top + 1) * (right - left + 1)
                self.assertEqual(
                    sum(r * c for _, _, r, c in pieces), columns * rows - covered, pieces
                )
                self.assert_frozen(t, "kitty")
                t.send("\x1b")
                self.settled(t, lambda: "Notificações" not in self.screen(t))
                self.assert_updates(t, "kitty")
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()

    def test_a_shared_screen_plays_live_switches_and_freezes_under_panels(self):
        for protocol in protocols("kitty", "sixel", "iterm2", "chafa", "light"):
            with self.subTest(protocol=protocol), RealtimeMock() as server:
                helper = media.MediaTerminal()
                helper.include_icons = True
                mode = "light" if protocol == "light" else None
                t = self.open(helper, server, protocol, mode=mode)
                try:
                    self.settled(t, lambda: len(self.tracks(server)) >= 4)
                    # Enter on the first screen keeps its subscription while it plays.
                    t.send("\r")
                    self.wait(t, "1/2")
                    self.settled(
                        t, lambda: self.tracks(server)[-1] == ("track_subscribe", SHARERS[0])
                    )
                    self.assertIn("[▦", self.screen(t))
                    self.assert_updates(t, protocol)
                    self.assert_updates(t, protocol)
                    self.assertEqual(self.tracks(server)[-1], ("track_subscribe", SHARERS[0]))
                    # → changes to the other screen, one subscription at a time.
                    t.send("\x1b[C")
                    self.wait(t, "2/2")
                    self.settled(
                        t, lambda: self.tracks(server)[-1] == ("track_subscribe", SHARERS[1])
                    )
                    self.assert_updates(t, protocol)
                    self.assert_one_at_a_time(server)
                    # The notification center freezes the picture and cuts it
                    # around itself while it opens, updates and resizes.
                    frames = len(t.stream.frame_positions)
                    t.send("\x04")
                    self.wait(t, "Notificações")
                    top, left, bottom, right = self.card(t, "Notificações")

                    def inside(y, x):
                        return top <= y <= bottom and left <= x <= right

                    if protocol == "kitty":
                        self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                    self.assert_frozen(t, protocol)
                    t.send("x")
                    self.wait(t, "Buscar: x")
                    if protocol == "kitty":
                        self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                    elif protocol in ("sixel", "iterm2"):
                        self.assertFalse(
                            any(inside(y, x) for y, x in self.pictures(t, frames)),
                            (self.pictures(t, frames), (top, left, bottom, right)),
                        )
                    t.resize(36, 200)
                    self.wait(t, "Notificações")
                    if protocol == "kitty":
                        self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                    self.assert_frozen(t, protocol)
                    t.send("\x1b")
                    self.settled(t, lambda: "Notificações" not in self.screen(t))
                    self.assert_updates(t, protocol)
                    # Esc goes back to the grid: the subscription ends and the
                    # last frame stays as that screen's thumbnail.
                    count = len(self.tracks(server))
                    t.send("\x1b")
                    self.wait(t, "[⟳")
                    self.settled(
                        t, lambda: ("track_unsubscribe", SHARERS[1]) in self.tracks(server)[count:]
                    )
                    if protocol == "kitty":
                        self.settled(t, lambda: len(self.thumbnail_placements(t)) >= 2)
                    elif protocol in ("chafa", "light"):
                        self.settled(t, lambda: self.coloured_cells(t) > 40)
                    t.read(1.0)
                    self.assertNotIn(("track_subscribe", SHARERS[1]), self.tracks(server)[count:])
                    self.assert_one_at_a_time(server)
                    self.assertFalse(
                        any(e.get("type") == "voice_leave" for e in server.ws_messages)
                    )
                finally:
                    self.assertTrue(t.close())
                    helper.doCleanups()
                    helper.tearDown()

    def pictures(self, t, start):
        """Where Sixel or iTerm2 pictures wider than two emoji cells were sent."""
        return [
            position
            for frame, protocol, position in zip(
                t.stream.frames[start:],
                t.stream.protocols[start:],
                t.stream.frame_positions[start:],
            )
            if protocol != "kitty" and media.raster_dimensions(protocol, frame)[0] > 64
        ]

    def popup(self, t, title):
        """A popup titled on its top border: top, left, bottom, right (inclusive)."""
        top = next(y for y in range(t.screen.lines) if title in self.row(t, y))
        start = self.row(t, top).index(title)
        left = self.row(t, top).rfind("l", 0, start)
        right = self.row(t, top).index("k", start)
        bottom = next(y for y in range(top + 1, t.screen.lines) if self.row(t, y)[left] == "m")
        return top, left, bottom, right

    def test_emoji_and_command_popups_cut_and_freeze_the_live_screen(self):
        for protocol in protocols("kitty", "sixel", "chafa"):
            with self.subTest(protocol=protocol), RealtimeMock() as server:
                helper = media.MediaTerminal()
                helper.include_icons = True
                t = self.open(helper, server, protocol)
                try:
                    self.settled(t, lambda: len(self.tracks(server)) >= 4)
                    t.send("\r")
                    self.wait(t, "1/2")
                    # Writing in the chat leaves the screen playing.
                    self.click_label(t, "> Conversar")
                    self.wait(t, "Foco: Mensagem")
                    self.assert_updates(t, protocol)
                    for opening, title, typed in (
                        ("\x05", "Emojis · Esc voltar", "s"),
                        ("/", " Comandos ", "a"),
                    ):
                        frames = len(t.stream.frame_positions)
                        t.send(opening)
                        self.wait(t, title)
                        top, left, bottom, right = self.popup(t, title)
                        if protocol == "kitty":
                            self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                        self.assert_frozen(t, protocol)
                        t.send(typed)
                        t.read(0.5)
                        if protocol == "kitty":
                            self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                        elif protocol == "sixel":
                            self.assertFalse(
                                any(
                                    top <= y <= bottom and left <= x <= right
                                    for y, x in self.pictures(t, frames)
                                ),
                                (self.pictures(t, frames), (top, left, bottom, right)),
                            )
                        t.resize(38, 210 if title == " Comandos " else 200)
                        self.wait(t, title)
                        if protocol == "kitty":
                            self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                        t.send("\x1b")
                        self.settled(t, lambda: title not in self.screen(t))
                        t.send("\x03")
                        self.assert_updates(t, protocol)
                    self.assertEqual(self.tracks(server)[-1], ("track_subscribe", SHARERS[0]))
                    self.assert_one_at_a_time(server)
                    self.assertFalse(
                        server.sent_messages if hasattr(server, "sent_messages") else []
                    )
                finally:
                    self.assertTrue(t.close())
                    helper.doCleanups()
                    helper.tearDown()

    def test_a_live_screen_ends_with_its_share_and_follows_the_mouse(self):
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            t = self.open(helper, server, None)
            try:
                self.settled(t, lambda: len(self.tracks(server)) >= 4)
                # A click on the second screen's tile opens it live.
                row = next(
                    y for y in range(t.screen.lines) if "Autor indisp" in self.row(t, y)[27:]
                )
                column = self.row(t, row).index("Autor indisp", 27)
                t.click(row - 2, column + 2)
                self.wait(t, "2/2")
                self.settled(t, lambda: self.tracks(server)[-1] == ("track_subscribe", SHARERS[1]))
                # [◀] goes to the first; a right click over the picture, back to the grid.
                self.click_label(t, "[◀]")
                self.wait(t, "1/2")
                self.settled(t, lambda: self.tracks(server)[-1] == ("track_subscribe", SHARERS[0]))
                t.send(f"\x1b[<2;{column + 1};{row - 1}M\x1b[<2;{column + 1};{row - 1}m")
                self.wait(t, "[⟳")
                # [▦ Grade] also goes back; when the sharer stops, the grid returns.
                t.send("\r")
                self.wait(t, "1/2")
                server.emit(
                    dict(
                        type="voice_state_update",
                        channel_id=VOICE,
                        user_id=SHARERS[0],
                        muted=False,
                        camera_on=False,
                        screen_sharing=False,
                    )
                )
                self.wait(t, "A transmissão terminou.")
                self.wait(t, "[⟳")
                self.settled(
                    t, lambda: self.tracks(server)[-1] == ("track_unsubscribe", SHARERS[0])
                )
                # One screen left: no arrows, and the only screen opens with Enter.
                t.send("\x1bOH\r")
                self.wait(t, "▶ Autor indisp")
                self.assertNotIn("[◀]", self.screen(t))
                self.click_label(t, "[▦")
                self.wait(t, "[⟳")
                self.assert_one_at_a_time(server)
                self.assertFalse(any(e.get("type") == "voice_leave" for e in server.ws_messages))
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()

    def share(self, server, user, sharing=True, audio=None):
        state = dict(
            type="voice_state_update",
            channel_id=VOICE,
            user_id=user,
            muted=False,
            camera_on=False,
            screen_sharing=sharing,
        )
        if audio is not None:
            state["screen_audio"] = audio
        server.emit(state)

    def test_screen_audio_plays_only_with_its_live_screen(self):
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            t = self.open(helper, server, None, audio={SHARERS[0]: True})
            try:
                self.settled(t, lambda: len(self.tracks(server)) >= 4)
                # Thumbnails never listen.
                self.assertEqual(self.tracks(server, "screen_audio"), [])
                t.send("\r")
                self.wait(t, "1/2")
                # The sound follows the picture, never before it.
                self.settled(
                    t,
                    lambda: (
                        self.tracks(server, "screen_audio") == [("track_subscribe", SHARERS[0])]
                    ),
                )
                kinds = [
                    (e.get("kind"), e["type"])
                    for e in server.ws_messages
                    if e.get("type", "").startswith("track_")
                    and e.get("publisher_id") == SHARERS[0]
                ]
                self.assertEqual(
                    kinds[-2:], [("screen", "track_subscribe"), ("screen_audio", "track_subscribe")]
                )
                self.wait(t, "[♫ Áudio da tela]")
                t.send("o")
                self.wait(t, "Áudio da tela desativado.")
                self.wait(t, "[♫× Áudio da tela]")
                t.send("o")
                self.wait(t, "Áudio da tela ativado.")
                # The other screen has no sound: nothing to listen to, no button.
                t.send("\x1b[C")
                self.wait(t, "2/2")
                self.settled(
                    t,
                    lambda: (
                        self.tracks(server, "screen_audio")[-1] == ("track_unsubscribe", SHARERS[0])
                    ),
                )
                self.assertNotIn("Áudio da tela]", self.screen(t))
                t.send("\x1b[D")
                self.wait(t, "1/2")
                self.settled(
                    t,
                    lambda: (
                        self.tracks(server, "screen_audio")[-1] == ("track_subscribe", SHARERS[0])
                    ),
                )
                # The sharer stops sending sound, then sends it again: the
                # picture goes on and the sound follows.
                count = len(self.tracks(server))
                self.share(server, SHARERS[0], audio=False)
                self.settled(
                    t,
                    lambda: (
                        self.tracks(server, "screen_audio")[-1] == ("track_unsubscribe", SHARERS[0])
                    ),
                )
                self.settled(t, lambda: "Áudio da tela]" not in self.screen(t))
                self.share(server, SHARERS[0], audio=True)
                self.settled(
                    t,
                    lambda: (
                        self.tracks(server, "screen_audio")[-1] == ("track_subscribe", SHARERS[0])
                    ),
                )
                self.assertEqual(len(self.tracks(server)), count)
                # A refusal from a distant server, a second later, is tried
                # again later; the call goes on.
                listened = len(self.tracks(server, "screen_audio"))
                t.read(1.0)  # Temporal: the answer comes after the requests settle.
                server.emit(
                    dict(type="error", message="faixa indisponível", code="voice-not-found")
                )
                self.settled(
                    t,
                    lambda: (
                        self.tracks(server, "screen_audio")[listened:].count(
                            ("track_subscribe", SHARERS[0])
                        )
                        >= 1
                    ),
                    seconds=6,
                )
                self.assertFalse(any(e.get("type") == "voice_leave" for e in server.ws_messages))
                # Back in the grid, nothing is listened to or watched.
                t.send("\x1b")
                self.wait(t, "[⟳")
                self.settled(
                    t,
                    lambda: (
                        self.tracks(server, "screen_audio")[-1] == ("track_unsubscribe", SHARERS[0])
                    ),
                )
                self.settled(
                    t, lambda: ("track_unsubscribe", SHARERS[0]) in self.tracks(server)[count:]
                )
                self.assert_one_at_a_time(server, kinds=("screen",))
                # The refused subscription held nothing: its retry is the next one.
                subscribe, unsubscribe = (
                    ("track_subscribe", SHARERS[0]),
                    ("track_unsubscribe", SHARERS[0]),
                )
                self.assertEqual(
                    self.tracks(server, "screen_audio"),
                    [
                        subscribe,
                        unsubscribe,
                        subscribe,
                        unsubscribe,
                        subscribe,
                        subscribe,
                        unsubscribe,
                    ],
                )
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()

    def test_servers_without_screen_audio_never_get_its_subscriptions(self):
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            t = self.open(helper, server, None)
            try:
                self.settled(t, lambda: len(self.tracks(server)) >= 4)
                t.send("\r")
                self.wait(t, "1/2")
                self.settled(t, lambda: self.tracks(server)[-1] == ("track_subscribe", SHARERS[0]))
                t.read(1.5)
                self.assertEqual(self.tracks(server, "screen_audio"), [])
                self.assertNotIn("Áudio da tela]", self.screen(t))
                t.send("o")
                t.read(0.5)
                self.assertNotIn("Áudio da tela]", self.screen(t))
                self.assertNotIn("> o", self.screen(t))
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()

    def shares(self, server):
        return [
            e["type"] for e in server.ws_messages if e.get("type", "").startswith("screen_share")
        ]

    def test_sharing_your_screen_announces_previews_and_stops(self):
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            t = self.open(helper, server, None, extra={"PAPO_SCREEN_CAPTURE_TEST": "3"})
            try:
                self.settled(t, lambda: len(self.tracks(server)) >= 4)
                # Esc and [Cancelar] leave without telling the server anything.
                t.send("s")
                self.wait(t, "Compartilhar tela")
                self.wait(t, "> TEST-1 · 1280×720 (principal)")
                self.assertIn("Todas as telas · 3840×720", self.screen(t))
                t.send("\x1b")
                self.settled(t, lambda: "Compartilhar tela" not in self.screen(t))
                self.click_label(t, "[▣ Compartilhar]")
                self.wait(t, "Compartilhar tela")
                self.click_label(t, "TEST-3")
                self.wait(t, "> TEST-3")
                self.click_label(t, "[Cancelar]")
                self.settled(t, lambda: "Compartilhar tela" not in self.screen(t))
                self.assertEqual(self.shares(server), [])
                # ↓ chooses the monitor, Tab reaches the options, ← → change
                # them, Space the pointer; Enter shares.
                t.send("s")
                self.wait(t, "> TEST-1")
                t.send("\x1b[B\t\x1b[D\t\x1b[C\t ")
                self.wait(t, "> TEST-2")
                self.wait(t, "[720p]")
                self.wait(t, "[30]")
                self.wait(t, "[ ] Mostrar o cursor")
                t.send("\r")
                self.wait(t, "Iniciando o compartilhamento da tela…")
                self.settled(t, lambda: self.shares(server) == ["screen_share_start"])
                start = next(e for e in server.ws_messages if e.get("type") == "screen_share_start")
                self.assertEqual(start.get("channel_id"), VOICE)
                self.wait(t, "[▣ Iniciando…]")
                # The server reports you sharing: your tile comes first with
                # its preview, and the footer says so for as long as it lasts.
                self.share(server, SELF)
                self.wait(t, "Você está compartilhando a tela.")
                self.wait(t, "[▣ Parar]")
                self.wait(t, "Compartilhando a tela")
                self.settled(t, lambda: "Transmitindo a tela" not in self.screen(t))
                labels = next(line for line in t.screen.display if "josé (você)" in line[27:])
                self.assertLess(labels.index("josé (você)"), labels.index("Apelido"), labels)
                # The choices are saved on this device for the next time.
                self.click_label(t, "[▣ Parar]")
                self.wait(t, "Compartilhamento de tela encerrado.")
                self.settled(
                    t, lambda: self.shares(server) == ["screen_share_start", "screen_share_stop"]
                )
                self.share(server, SELF, sharing=False)
                self.wait(t, "[▣ Compartilhar]")
                self.settled(t, lambda: "Compartilhando a tela" not in self.screen(t))
                t.send("s")
                self.wait(t, "[720p]")
                self.assertIn("[ ] Mostrar o cursor", self.screen(t))
                # A refusal ends the share alone, undoing its announcement.
                t.send("\r")
                self.settled(t, lambda: self.shares(server).count("screen_share_start") == 2)
                server.emit(dict(type="error", message="sem permissão", code="voice-forbidden"))
                self.wait(t, "Você não tem permissão para compartilhar a tela nesta chamada.")
                self.settled(t, lambda: self.shares(server).count("screen_share_stop") == 2)
                self.wait(t, "[▣ Compartilhar]")
                # So does the server ending it.
                t.send("s")
                self.wait(t, "Compartilhar tela")
                t.send("\r")
                self.settled(t, lambda: self.shares(server).count("screen_share_start") == 3)
                self.share(server, SELF)
                self.wait(t, "[▣ Parar]")
                self.share(server, SELF, sharing=False)
                self.wait(t, "O servidor encerrou o compartilhamento da tela.")
                self.settled(t, lambda: self.shares(server).count("screen_share_stop") == 3)
                self.wait(t, "[▣ Compartilhar]")
                # Your own screen is never subscribed to, and the call went on.
                self.assert_one_at_a_time(server)
                self.assertFalse(any(e.get("type") == "voice_leave" for e in server.ws_messages))
                self.assertIn("[Sair da chamada]", self.screen(t))
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()

    def saved_share(self, t):
        """The share choices in this device's configuration file."""
        path = Path(t.configuration.name) / "papo-tui/config.json"
        return json.loads(path.read_text(encoding="utf-8"))["screen_share"]

    def test_the_share_dialog_offers_the_computers_audio_and_remembers_the_choice(self):
        checked = "[x] Compartilhar o áudio do computador"
        unchecked = "[ ] Compartilhar o áudio do computador"
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            t = self.open(helper, server, None, extra={"PAPO_SCREEN_CAPTURE_TEST": "3"})
            try:
                self.settled(t, lambda: len(self.tracks(server)) >= 4)
                # On by default, below the pointer, inside the dialog's frame.
                t.send("s")
                self.wait(t, "Compartilhar tela")
                self.wait(t, checked)
                self.assertIn("[x] Mostrar o cursor", self.screen(t))
                top, left, bottom, right = self.card(t, "Compartilhar tela")
                row = next(y for y in range(t.screen.lines) if checked in self.row(t, y))
                self.assertTrue(top < row < bottom)
                self.assertGreater(
                    row,
                    next(y for y in range(t.screen.lines) if "Mostrar o cursor" in self.row(t, y)),
                )
                # Tab reaches it after the pointer: Space unchecks it, and only it.
                t.send("\t\t\t\t ")
                self.wait(t, unchecked)
                self.assertIn("[x] Mostrar o cursor", self.screen(t))
                # Shift+Tab goes back to the pointer, the next Tab to the audio again.
                t.send("\x1b[Z ")
                self.wait(t, "[ ] Mostrar o cursor")
                self.assertIn(unchecked, self.screen(t))
                t.send("\t ")
                self.wait(t, checked)
                # A click toggles it as well.
                self.click_label(t, checked)
                self.wait(t, unchecked)
                # Esc keeps nothing: the choice is saved only by sharing.
                t.send("\x1b")
                self.settled(t, lambda: "Compartilhar tela" not in self.screen(t))
                t.send("s")
                self.wait(t, checked)
                self.click_label(t, checked)
                self.wait(t, unchecked)
                t.send("\r")
                self.settled(t, lambda: self.shares(server) == ["screen_share_start"])
                self.settled(t, lambda: self.saved_share(t).get("audio") is False)
                self.assertTrue(self.saved_share(t)["cursor"])
                self.share(server, SELF)
                self.wait(t, "[▣ Parar]")
                self.click_label(t, "[▣ Parar]")
                self.settled(
                    t, lambda: self.shares(server) == ["screen_share_start", "screen_share_stop"]
                )
                self.share(server, SELF, sharing=False)
                self.wait(t, "[▣ Compartilhar]")
                # The next time starts from it; ↑ from [Cancelar] reaches it too.
                t.send("s")
                self.wait(t, unchecked)
                t.send("\t\t\t\t\t\t\x1b[A ")
                self.wait(t, checked)
                t.send("\r")
                self.settled(t, lambda: self.shares(server).count("screen_share_start") == 2)
                self.settled(t, lambda: self.saved_share(t).get("audio") is True)
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()

    def test_the_share_dialog_without_the_computers_audio_looks_as_before(self):
        extra = {"PAPO_SCREEN_CAPTURE_TEST": "3"}
        sizes = {}
        for name, environment in (
            ("with", extra),
            ("without", dict(extra, PAPO_VOICE_FAKE_MEDIA_NO_AUDIO="1")),
        ):
            with self.subTest(audio=name), RealtimeMock() as server:
                helper = media.MediaTerminal()
                t = self.open(helper, server, None, extra=environment)
                try:
                    self.settled(t, lambda: len(self.tracks(server)) >= 4)
                    t.send("s")
                    self.wait(t, "[x] Mostrar o cursor")
                    top, _, bottom, _ = self.card(t, "Compartilhar tela")
                    sizes[name] = bottom - top
                    if name == "with":
                        self.assertIn("áudio do computador", self.screen(t))
                        continue
                    self.assertNotIn("áudio do computador", self.screen(t))
                    # Tab goes from the pointer to [Compartilhar], not to a missing option:
                    # Space unchecks the pointer, and after the next Tab it shares.
                    t.send("\t\t\t \t ")
                    self.settled(t, lambda: self.shares(server) == ["screen_share_start"])
                    self.settled(t, lambda: self.saved_share(t).get("cursor") is False)
                    self.assertTrue(self.saved_share(t)["audio"])
                    self.share(server, SELF)
                    self.wait(t, "[▣ Parar]")
                    self.click_label(t, "[▣ Parar]")
                    self.settled(t, lambda: len(self.shares(server)) == 2)
                    self.share(server, SELF, sharing=False)
                    self.wait(t, "[▣ Compartilhar]")
                    # ↑ from [Cancelar] reaches the pointer, which Space checks again.
                    t.send("s")
                    self.wait(t, "[ ] Mostrar o cursor")
                    t.send("\t\t\t\t\t\x1b[A ")
                    self.wait(t, "[x] Mostrar o cursor")
                    self.assertNotIn("áudio do computador", self.screen(t))
                    t.send("\x1b")
                    self.settled(t, lambda: "Compartilhar tela" not in self.screen(t))
                finally:
                    self.assertTrue(t.close())
                    helper.doCleanups()
                    helper.tearDown()
        # The sound's row is the only one the dialog gains.
        self.assertEqual(sizes["with"], sizes["without"] + 1)

    def test_the_share_dialog_with_the_computers_audio_fits_the_smallest_terminal_as_before(self):
        # Two monitors and the whole desktop: the dialog needs 15 rows without the sound, and
        # must need no more with it, losing the blank row above its buttons to make room.
        for name, environment in (
            ("without", {"PAPO_VOICE_FAKE_MEDIA_NO_AUDIO": "1"}),
            ("with", {}),
        ):
            with self.subTest(audio=name), RealtimeMock() as server:
                helper = media.MediaTerminal()
                t = self.open(
                    helper, server, None, extra=dict(environment, PAPO_SCREEN_CAPTURE_TEST="2")
                )
                try:
                    self.settled(t, lambda: len(self.tracks(server)) >= 3)
                    t.resize(14, 100)
                    t.send("s")
                    t.read(0.5)
                    # One row short, the dialog is not drawn.
                    self.assertNotIn("Compartilhar tela", self.screen(t))
                    t.resize(15, 100)
                    self.wait(t, "Compartilhar tela")
                    self.wait(t, "[x] Mostrar o cursor")
                    rows = [self.row(t, y) for y in range(t.screen.lines)]
                    buttons = next(y for y, r in enumerate(rows) if "[Compartilhar]" in r)
                    if name == "with":
                        sound = next(y for y, r in enumerate(rows) if "áudio do computador" in r)
                        self.assertEqual(buttons, sound + 1)
                    else:
                        self.assertNotIn("áudio do computador", self.screen(t))
                    # The buttons answer to the click where they are drawn.
                    self.click_label(t, "[Cancelar]")
                    self.settled(t, lambda: "Compartilhar tela" not in self.screen(t))
                    self.assertEqual(self.shares(server), [])
                    if name == "without":
                        continue
                    # With room for it, the blank row is back above the buttons.
                    t.resize(16, 100)
                    t.send("s")
                    self.wait(t, "áudio do computador")
                    rows = [self.row(t, y) for y in range(t.screen.lines)]
                    sound = next(y for y, r in enumerate(rows) if "áudio do computador" in r)
                    buttons = next(y for y, r in enumerate(rows) if "[Compartilhar]" in r)
                    self.assertEqual(buttons, sound + 2)
                    self.click_label(t, "[Compartilhar]")
                    self.settled(t, lambda: self.shares(server) == ["screen_share_start"])
                finally:
                    self.assertTrue(t.close())
                    helper.doCleanups()
                    helper.tearDown()

    def test_the_computers_audio_option_is_drawn_and_toggled_in_every_mode(self):
        for mode in ("light", "ultralight"):
            with self.subTest(mode=mode), RealtimeMock() as server:
                helper = media.MediaTerminal()
                t = self.open(
                    helper, server, None, mode=mode, extra={"PAPO_SCREEN_CAPTURE_TEST": "1"}
                )
                try:
                    t.send("s")
                    self.wait(t, "[x] Compartilhar o áudio do computador")
                    self.assertIn("[x] Mostrar o cursor", self.screen(t))
                    self.click_label(t, "[x] Compartilhar o áudio do computador")
                    self.wait(t, "[ ] Compartilhar o áudio do computador")
                    self.assertIn("[x] Mostrar o cursor", self.screen(t))
                    t.send("\x1b")
                    self.settled(t, lambda: "Compartilhar tela" not in self.screen(t))
                finally:
                    self.assertTrue(t.close())
                    helper.doCleanups()
                    helper.tearDown()

    def test_your_own_preview_changes_without_leaving_its_tile_empty(self):
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            helper.include_icons = True
            t = self.open(helper, server, "kitty", extra={"PAPO_SCREEN_CAPTURE_TEST": "3"})
            try:
                self.settled(t, lambda: len(self.thumbnail_placements(t)) >= 2)
                t.send("s")
                self.wait(t, "Compartilhar tela")
                t.send("\r")
                self.settled(t, lambda: self.shares(server) == ["screen_share_start"])
                self.share(server, SELF)
                self.wait(t, "Parar]")
                # Your tile joins the two screens already shown, with its preview.
                self.settled(t, lambda: len(self.thumbnail_placements(t)) >= 3)

                # The preview is a new picture every second, and each takes the place of the one
                # before in a single frame: a frame that only took the old one away would show
                # the tile empty until the next, a blink a second.
                t.read(1.5)
                begin, deadline = len(t.output), time.monotonic() + 3.5
                while time.monotonic() < deadline:
                    t.read(0.03)
                replaced, emptied = 0, []
                for frame in bytes(t.output[begin:]).split(b"\x1b[?2026l"):
                    actions = [
                        dict(f.split(b"=", 1) for f in head.split(b",") if b"=" in f).get(b"a")
                        for head in re.findall(rb"\x1b_G([^;\x1b]*)", frame)
                    ]
                    if b"d" in actions and b"p" not in actions:
                        emptied.append(actions)
                    replaced += b"d" in actions and b"p" in actions
                self.assertEqual(emptied, [])
                self.assertGreaterEqual(replaced, 3)
                self.assertGreaterEqual(len(self.thumbnail_placements(t)), 3)
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()

    def test_sharing_says_why_it_is_unavailable(self):
        for extra, notice in (
            (
                {"WAYLAND_DISPLAY": "", "DISPLAY": ":87"},
                "Não foi possível abrir a tela X11",
            ),
            (
                {"WAYLAND_DISPLAY": "", "DISPLAY": ""},
                "Não há sessão gráfica para compartilhar",
            ),
        ):
            with self.subTest(notice=notice), RealtimeMock() as server:
                helper = media.MediaTerminal()
                t = self.open(helper, server, None, extra=extra)
                try:
                    t.send("s")
                    self.wait(t, notice)
                    self.assertNotIn("Compartilhar tela", self.screen(t))
                    self.assertEqual(self.shares(server), [])
                finally:
                    self.assertTrue(t.close())
                    helper.doCleanups()
                    helper.tearDown()

    def test_the_share_dialog_cuts_the_thumbnails_under_it(self):
        for protocol in protocols("kitty", "sixel", "chafa"):
            with self.subTest(protocol=protocol), RealtimeMock() as server:
                helper = media.MediaTerminal()
                helper.include_icons = True
                t = self.open(helper, server, protocol, extra={"PAPO_SCREEN_CAPTURE_TEST": "3"})
                try:
                    self.settled(t, lambda: len(self.tracks(server)) >= 4)
                    if protocol == "kitty":
                        self.settled(t, lambda: len(self.thumbnail_placements(t)) >= 2)
                    frames = len(t.stream.frame_positions)
                    t.send("s")
                    self.wait(t, "Compartilhar tela")
                    top, left, bottom, right = self.card(t, "Compartilhar tela")

                    def covered():
                        return any(
                            top <= y <= bottom and left <= x <= right
                            for y, x in self.pictures(t, frames)
                        )

                    if protocol == "kitty":
                        self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                    t.send("\x1b[B")
                    self.wait(t, "> TEST-2")
                    t.resize(38, 200)
                    self.wait(t, "> TEST-2")
                    if protocol == "kitty":
                        self.settled(t, lambda: self.uncovered(t, self.thumbnail_placements(t)))
                    elif protocol == "sixel":
                        t.read(0.8)
                        top, left, bottom, right = self.card(t, "Compartilhar tela")
                        self.assertFalse(covered(), self.pictures(t, frames))
                    t.send("\x1b")
                    self.settled(t, lambda: "Compartilhar tela" not in self.screen(t))
                    if protocol == "kitty":
                        self.settled(t, lambda: len(self.thumbnail_placements(t)) >= 2)
                    elif protocol == "chafa":
                        self.settled(t, lambda: self.coloured_cells(t) > 40)
                    self.assertEqual(self.shares(server), [])
                finally:
                    self.assertTrue(t.close())
                    helper.doCleanups()
                    helper.tearDown()

    def click_label(self, t, label):
        row = next(y for y in range(t.screen.lines) if label in self.row(t, y))
        t.click(row, self.row(t, row).index(label) + 1)

    def test_ultralight_and_calls_you_are_not_in_never_subscribe(self):
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            t = self.open(helper, server, None, mode="ultralight")
            try:
                self.wait(t, "Transmitindo a tela")
                t.read(1.5)
                self.assertEqual(self.tracks(server), [])
                t.send("\r")
                self.wait(t, "Perfil do membro")
                t.send("\x1b")
                self.settled(t, lambda: "Perfil do membro" not in self.screen(t))
                self.assertEqual(self.tracks(server), [])
                # Leaving keeps the view; the call you are no longer in is not watched.
                t.send("x")
                self.settled(
                    t, lambda: any(e.get("type") == "voice_leave" for e in server.ws_messages)
                )
                server.emit(dict(type="voice_leave", channel_id=VOICE, user_id=SELF))
                self.wait(t, "[Entrar na chamada]")
                t.read(1.0)
                self.assertEqual(self.tracks(server), [])
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()

    def answer_routes(self, server, state, peer):
        """Answer each screen subscription change as a server that reports its
        routes does (papo-backend#57), on the second slot. A late snapshot and
        one of an earlier entry follow each; applied, they would take the
        route away."""
        changes = [
            e
            for e in server.ws_messages
            if e.get("type") in ("track_subscribe", "track_unsubscribe")
            and e.get("kind") == "screen"
        ]
        for change in changes[state["answered"] :]:
            if change["type"] == "track_subscribe":
                state["routed"] = change["publisher_id"]
            elif change["publisher_id"] == state["routed"]:
                state["routed"] = None
            state["revision"] += 2
            route = dict(
                track_id="papo-video-1",
                user_id=state["routed"],
                kind="screen",
                rtp_route_id=state["revision"],
            )
            for snapshot in (
                (peer, state["revision"], [route] if state["routed"] else []),
                (peer, state["revision"] - 1, []),
                ("peer-earlier", state["revision"] + 100, []),
            ):
                server.emit(
                    dict(
                        type="voice_video_routes",
                        channel_id=VOICE,
                        peer_id=snapshot[0],
                        revision=snapshot[1],
                        routes=snapshot[2],
                    )
                )
        state["answered"] = len(changes)

    def test_thumbnails_follow_the_routes_of_this_entry(self):
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            t = self.open(helper, server, None, peer="peer-current")
            try:
                # From its first snapshot on, the server's routes alone say
                # which slot carries a screen.
                server.emit(
                    dict(
                        type="voice_video_routes",
                        channel_id=VOICE,
                        peer_id="peer-current",
                        revision=1,
                        routes=[],
                    )
                )
                state = dict(answered=0, revision=1, routed=None)
                deadline = time.monotonic() + 15
                while time.monotonic() < deadline and not (
                    len(self.tracks(server)) >= 4 and self.coloured_cells(t) > 40
                ):
                    self.answer_routes(server, state, "peer-current")
                    t.read(0.03)
                self.assertEqual(
                    self.tracks(server)[:4],
                    [
                        ("track_subscribe", SHARERS[0]),
                        ("track_unsubscribe", SHARERS[0]),
                        ("track_subscribe", SHARERS[1]),
                        ("track_unsubscribe", SHARERS[1]),
                    ],
                )
                self.assertGreater(self.coloured_cells(t), 40, self.screen(t))
                self.assert_one_at_a_time(server)
                self.assertFalse(any(e.get("type") == "voice_leave" for e in server.ws_messages))
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()

    def test_thumbnails_refresh_follow_sharing_and_survive_refusals(self):
        with RealtimeMock() as server:
            helper = media.MediaTerminal()
            t = self.open(helper, server, None)
            try:
                self.settled(t, lambda: len(self.tracks(server)) >= 4)
                # r captures every screen again, still one at a time.
                t.send("r")
                self.settled(t, lambda: len(self.tracks(server)) >= 8)
                self.assert_one_at_a_time(server)
                # A screen the server cannot forward yet is retried later; the
                # call goes on.
                count = len(self.tracks(server))
                server.emit(
                    dict(
                        type="voice_state_update",
                        channel_id=VOICE,
                        user_id=SHARERS[1],
                        muted=False,
                        camera_on=False,
                        screen_sharing=False,
                    )
                )
                t.send("r")
                self.settled(t, lambda: len(self.tracks(server)) > count)
                server.emit(
                    dict(type="error", message="usuário não está na sala", code="voice-not-found")
                )
                t.read(1.5)
                self.assertFalse(any(e.get("type") == "voice_leave" for e in server.ws_messages))
                self.assertIn("[Sair", self.screen(t))
                self.settled(
                    t,
                    lambda: (
                        sum(
                            kind == "track_subscribe" and publisher == SHARERS[0]
                            for kind, publisher in self.tracks(server)[count:]
                        )
                        >= 1
                    ),
                    seconds=10,
                )
                # Who stopped sharing is never asked for again.
                self.assertNotIn(
                    ("track_subscribe", SHARERS[1]),
                    self.tracks(server)[count:],
                    self.tracks(server),
                )
                self.assert_one_at_a_time(server)
            finally:
                self.assertTrue(t.close())
                helper.doCleanups()
                helper.tearDown()


if __name__ == "__main__":
    test_main(2)
