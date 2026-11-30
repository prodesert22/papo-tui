"""PTY/protocol evidence for member panels; not real-emulator visual inspection."""

from test_context import protocols

from test_context import main as test_main

import base64
import hashlib
import subprocess
from pathlib import Path
import tempfile
from urllib.parse import urlsplit
import unittest

# This import consumes the binary and ffmpeg arguments, as in the media suite.
import terminal_media as media
from member_mock import MemberMock, AUTHOR
import terminal_interactions as interactions


class MemberMedia(unittest.TestCase):
    screen = interactions.MessageInteractions.screen
    wait = interactions.MessageInteractions.wait
    settled = interactions.MessageInteractions.settled

    @classmethod
    def setUpClass(cls):
        media.MediaTerminal.setUpClass()

    @classmethod
    def tearDownClass(cls):
        media.MediaTerminal.tearDownClass()

    def fixture(self):
        server = MemberMock()
        image = media.MediaTerminal.large_images["landscape"]
        server.avatar = base64.b64encode(media.MediaTerminal.images["png"]).decode()
        server.banner = hashlib.sha256(image).hexdigest()
        server.messages = server.messages[:2]
        for message in server.messages:
            message.update(
                author_id=AUTHOR,
                attachments=[
                    dict(
                        id=media.uuid(901),
                        mime_type="image/png",
                        original_file_name="History picture",
                        size_bytes=len(image),
                        moderation_status="clean",
                    )
                ],
            )
        server.messages[0]["content"] += " ☕"
        server.messages[1]["attachments"] = [
            dict(
                id=media.uuid(902),
                mime_type="video/mp4",
                original_file_name="History video",
                size_bytes=len(media.MediaTerminal.video),
                moderation_status="clean",
            )
        ]
        parent = server.api_handler

        def route(method, path, body):
            if urlsplit(path).path.endswith("/media/" + server.banner) and getattr(
                server, "banner_status", None
            ):
                return server.banner_status, None
            if "/attachments/" + media.uuid(902) in path:
                return 200, media.MediaTerminal.video, None, None, "video/mp4"
            if "/attachments/" in path or urlsplit(path).path.endswith("/media/" + server.banner):
                return 200, image, None, None, "image/png"
            return parent(method, path, body)

        server.api_handler = route
        return server

    @staticmethod
    def placement_dimensions(header):
        # Unscaled Kitty placements use c=0/r=0 and their explicit pixel size.
        columns = int(header.get(b"c", b"0")) or (int(header[b"w"]) + 7) // 8
        rows = int(header.get(b"r", b"0")) or (int(header[b"h"]) + 15) // 16
        return columns, rows

    def current_history_placements(self, terminal, left):
        current = {}
        stream = terminal.stream
        for header, (y, x) in zip(stream.placements, stream.placement_positions):
            key = (int(header[b"i"]), int(header[b"p"]))
            current[key] = (header, y, x)
        return [
            (header, y, x)
            for key, (header, y, x) in current.items()
            if key in stream.live_placements
            and y >= 6
            and 27 <= x < left
            and self.placement_dimensions(header)[0] > 6
        ]

    def test_drawer_menu_profile_resize_and_close_preserve_uncovered_media(self):
        for protocol in protocols("kitty", "sixel", "iterm2"):
            with self.subTest(protocol=protocol), self.fixture() as server:
                helper = media.MediaTerminal()
                helper.include_icons = True
                terminal = helper.open(server, protocol=protocol, size=(44, 180))
                try:
                    helper.wait_frames(terminal)
                    terminal.send("\x15")
                    self.wait(terminal, "Membros (6)")
                    self.wait(terminal, "Equipe")
                    interactions.MessageInteractions.click(self, terminal, "Conversar em #geral")
                    terminal.send("\x05")
                    self.wait(terminal, "Emojis")
                    terminal.resize(42, 170)
                    self.wait(terminal, "Emojis")
                    terminal.send("\x1b")
                    terminal.resize(44, 180)
                    terminal.send("\x15\x15")
                    self.wait(terminal, "Membros (6)")
                    terminal.send("/bob\n")
                    self.wait(terminal, "Membros (1)")
                    helper.wait_frames(terminal, 2)
                    terminal.send("m")
                    self.wait(terminal, "Bloquear")
                    self.assertTrue(any(x < 100 for y, x in terminal.stream.frame_positions))
                    terminal.send("\x1b\n")
                    self.wait(terminal, "@bob")
                    self.settled(
                        terminal,
                        lambda: any("/media/" in path for method, path, *_ in server.requests),
                    )
                    # Check current live occurrences, rather than a historical frame.
                    if protocol == "kitty":
                        self.settled(
                            terminal, lambda: bool(self.current_history_placements(terminal, 58))
                        )
                        for header, y, x in self.current_history_placements(terminal, 58):
                            columns, rows = self.placement_dimensions(header)
                            self.assertTrue(
                                x + columns <= 58 or y + rows <= 6 or y >= 35,
                                "History pixels must not overlap the profile",
                            )
                    else:
                        self.settled(terminal, lambda: len(terminal.stream.frames) >= 3)
                    before = sum("/attachments/" in path for method, path, *_ in server.requests)
                    terminal.resize(38, 130)
                    self.wait(terminal, "@bob")
                    terminal.send("\x1b\x15")
                    self.wait(terminal, "Conversar em #geral")
                    interactions.MessageInteractions.click(self, terminal, "DMs")
                    self.wait(terminal, "Bia")
                    frames = len(terminal.stream.frame_positions)
                    reads = sum("/messages" in path for _, path, *_ in server.requests)
                    terminal.send("m")
                    self.wait(terminal, "Fechar DM")
                    menu_row = next(
                        i for i, line in enumerate(terminal.screen.display) if "Fechar DM" in line
                    )
                    menu_left = terminal.screen.display[menu_row].index("Fechar DM") - 1
                    if protocol == "kitty":
                        self.settled(
                            terminal, lambda: bool(self.current_history_placements(terminal, 129))
                        )
                        for header, y, x in self.current_history_placements(terminal, 129):
                            columns, rows = self.placement_dimensions(header)
                            self.assertTrue(
                                x + columns <= menu_left
                                or x >= menu_left + 30
                                or y + rows <= menu_row - 1
                                or y >= menu_row + 2,
                                "History pixels must not overlap the DM menu",
                            )
                    else:
                        self.settled(
                            terminal,
                            lambda: any(
                                y >= 6 and x >= 27 and (y >= menu_row + 2 or x >= menu_left + 30)
                                for y, x in terminal.stream.frame_positions[frames:]
                            ),
                        )
                    terminal.resize(36, 120)
                    self.wait(terminal, "Fechar DM")
                    terminal.send("\x1b")
                    self.settled(terminal, lambda: "Fechar DM" not in self.screen(terminal))
                    self.assertEqual(
                        sum("/messages" in path for _, path, *_ in server.requests), reads
                    )
                    self.assertEqual(
                        before, sum("/attachments/" in path for method, path, *_ in server.requests)
                    )
                    self.assertEqual(
                        sum("/media/" in path for method, path, *_ in server.requests), 1
                    )
                finally:
                    self.assertTrue(terminal.close())
                    helper.doCleanups()
                    helper.tearDown()

    def test_profile_card_shows_the_emoji_of_the_status_phrase_and_description(self):
        with self.fixture() as server:
            picture = base64.b64encode(media.MediaTerminal.images["png"]).decode()
            emojis = [
                dict(
                    id=media.uuid(900),
                    name="gato 界",
                    format="PNG",
                    image_blob=picture,
                    created_at="2026-10-14T10:00:00.000000Z",
                )
            ]
            parent = server.api_handler

            def route(method, path, body):
                if method == "GET" and urlsplit(path).path.endswith("/emojis"):
                    return 200, {"emojis": emojis, "has_more": False}
                return parent(method, path, body)

            server.api_handler = route
            bob = next(user for user in server.members if user["username"] == "bob")
            bob["status_message"] = "Em foco 😀"
            server.description = "Gosto de :gato 界: e café"
            helper = media.MediaTerminal()
            helper.include_icons = True
            terminal = helper.open(server, protocol="kitty", size=(44, 180))
            try:
                helper.wait_frames(terminal)
                terminal.send("\x15")
                self.wait(terminal, "Membros (6)")
                terminal.send("/bob\n")
                self.wait(terminal, "Membros (1)")
                terminal.send("\n")
                self.wait(terminal, "@bob")
                self.wait(terminal, "Em foco")
                self.wait(terminal, "Gosto de")

                def row(text):
                    return next(i for i, line in enumerate(terminal.screen.display) if text in line)

                def pictures(text):
                    stream = terminal.stream
                    at, left = row(text), terminal.screen.display[row(text)].index(text)
                    return {
                        (int(p[b"i"]), int(p[b"p"]))
                        for p, point in zip(stream.placements, stream.placement_positions)
                        if point[0] == at and point[1] > left
                    } & stream.live_placements

                self.settled(terminal, lambda: bool(pictures("Em foco") and pictures("Gosto de")))
                # Each picture stands where its text was.
                self.assertNotIn("😀", terminal.screen.display[row("Em foco")])
                self.assertNotIn(":gato 界:", terminal.screen.display[row("Gosto de")])
                self.assertIn("e café", terminal.screen.display[row("Gosto de")])
                # They belong to the card and go away with it.
                shown = pictures("Em foco") | pictures("Gosto de")
                terminal.send("\x1b")
                self.settled(terminal, lambda: "@bob" not in self.screen(terminal))
                self.settled(terminal, lambda: not shown & terminal.stream.live_placements)
            finally:
                self.assertTrue(terminal.close())

    def test_drawer_avatars_stay_under_settings_and_the_media_viewer(self):
        for protocol in protocols("kitty"):
            with self.subTest(protocol=protocol), self.fixture() as server:
                helper = media.MediaTerminal()
                helper.include_icons = True
                terminal = helper.open(server, protocol=protocol, size=(44, 180))
                try:
                    helper.wait_frames(terminal)
                    terminal.send("\x15")
                    self.wait(terminal, "Membros (6)")
                    row = next(
                        i for i, line in enumerate(terminal.screen.display) if "Membros (6)" in line
                    )
                    drawer = terminal.screen.display[row].index("Membros (6)") - 2

                    def drawer_avatars():
                        current = {}
                        stream = terminal.stream
                        for header, (y, x) in zip(stream.placements, stream.placement_positions):
                            current[(int(header[b"i"]), int(header[b"p"]))] = (header, y, x)
                        return [
                            (header, y, x)
                            for key, (header, y, x) in current.items()
                            if key in stream.live_placements and x >= drawer
                        ]

                    self.settled(terminal, lambda: bool(drawer_avatars()), seconds=10)

                    def frame(title, border):
                        display = terminal.screen.display
                        title_row = next(i for i, line in enumerate(display) if title in line)
                        top = title_row if border else title_row - 1
                        at = display[title_row].index(title)
                        left = display[top].rindex("l", 0, at)
                        right = display[top].index("k", at) + 1
                        # Cells, not the display text: wide emoji shift its indices.
                        bottom = next(
                            y
                            for y in range(top + 1, terminal.screen.lines)
                            if terminal.screen.buffer[y][left].data == "m"
                        )
                        return top, left, bottom + 1, right

                    for key, title, border in (
                        ("\x13", "Configurações", False),
                        ("\x1b\ue00a\n", "Mídia · Esc", True),
                    ):
                        terminal.send(key)
                        self.wait(terminal, title)
                        terminal.read(1)
                        top, left, bottom, right = frame(title, border)
                        # Settings sit in the middle: the drawer stays drawn beside it.
                        if not border:
                            self.assertTrue(drawer_avatars(), "\n".join(terminal.screen.display))
                            self.assertIn("Membros (6)", self.screen(terminal))
                        for header, y, x in drawer_avatars():
                            columns, rows = self.placement_dimensions(header)
                            self.assertTrue(
                                x + columns <= left or x >= right or y + rows <= top or y >= bottom,
                                (title, (y, x, rows, columns), (top, left, bottom, right)),
                            )
                        terminal.send("\x1b")
                        self.settled(terminal, lambda: title not in self.screen(terminal))
                    self.settled(terminal, lambda: bool(drawer_avatars()), seconds=10)
                finally:
                    self.assertTrue(terminal.close())
                    helper.doCleanups()
                    helper.tearDown()

    def test_emoji_suggestions_show_their_pictures_over_the_settings_window(self):
        with self.fixture() as server:
            picture = base64.b64encode(media.MediaTerminal.images["png"]).decode()
            emojis = [
                dict(
                    id=media.uuid(900),
                    name="gato 界",
                    format="PNG",
                    image_blob=picture,
                    created_at="2026-10-14T10:00:00.000000Z",
                )
            ]
            parent = server.api_handler

            def route(method, path, body):
                if method == "GET" and urlsplit(path).path.endswith("/emojis"):
                    return 200, {"emojis": emojis, "has_more": False}
                return parent(method, path, body)

            server.api_handler = route
            helper = media.MediaTerminal()
            helper.include_icons = True
            terminal = helper.open(server, protocol="kitty", size=(44, 180))
            try:
                helper.wait_frames(terminal)
                terminal.send("\x13")
                self.wait(terminal, "Seu perfil em")
                self.wait(terminal, "Descrição:")
                # The description, the third field of the form.
                # A space of the name is typed as an underscore.
                terminal.send("\x1bOB" * 3 + "\x15Gosto de :gato_界")
                self.wait(terminal, "Emojis ·")
                self.wait(terminal, "gato 界")

                def box():
                    """Rows and columns of the suggestions, inside their border."""
                    display = terminal.screen.display
                    top = next(i for i, line in enumerate(display) if "Emojis ·" in line)
                    left = display[top].index("Emojis ·")
                    bottom = next(
                        i for i in range(top + 1, len(display)) if "Tab/Enter" in display[i]
                    )
                    return top, bottom, left - 4, left + 48

                def tiles():
                    top, bottom, left, right = box()
                    stream = terminal.stream
                    return {
                        (int(p[b"i"]), int(p[b"p"]))
                        for p, (y, x) in zip(stream.placements, stream.placement_positions)
                        if top < y < bottom and left <= x < right
                    } & stream.live_placements

                # The server's emoji is listed with its picture, over the window.
                self.settled(terminal, lambda: bool(tiles()))
                shown = tiles()
                self.assertIn("Seu perfil em", self.screen(terminal))
                terminal.send("\t")
                self.settled(terminal, lambda: "Emojis ·" not in self.screen(terminal))
                # Taken: its name is in the field, and the pictures of the list are gone.
                self.wait(terminal, "Gosto de :gato 界:")
                self.settled(terminal, lambda: not shown & terminal.stream.live_placements)
                self.assertIn("Seu perfil em", self.screen(terminal))
            finally:
                self.assertTrue(terminal.close())

    def test_settings_perfil_previews_the_avatar_and_banner_inside_the_window(self):
        for protocol in protocols("kitty", "sixel", "iterm2"):
            with self.subTest(protocol=protocol), self.fixture() as server:
                helper = media.MediaTerminal()
                helper.include_icons = True
                terminal = helper.open(server, protocol=protocol, size=(44, 180))
                try:
                    helper.wait_frames(terminal)
                    frames = len(terminal.stream.frame_positions)
                    terminal.send("\x13")
                    self.wait(terminal, "Seu perfil em")
                    self.wait(terminal, "Apelido:")

                    def window():
                        display = terminal.screen.display
                        title_row = next(
                            i for i, line in enumerate(display) if "Configurações" in line
                        )
                        at = display[title_row].index("Configurações")
                        left = display[title_row - 1].rindex("l", 0, at)
                        right = display[title_row - 1].index("k", at) + 1
                        fields = next(i for i, line in enumerate(display) if "Apelido:" in line)
                        return title_row - 1, left, right, fields

                    def live():
                        current = {}
                        stream = terminal.stream
                        for header, (y, x) in zip(stream.placements, stream.placement_positions):
                            current[(int(header[b"i"]), int(header[b"p"]))] = (header, y, x)
                        return [
                            (header, y, x)
                            for key, (header, y, x) in current.items()
                            if key in stream.live_placements
                        ]

                    def preview():
                        top, left, right, fields = window()
                        return [
                            (self.placement_dimensions(header), y, x)
                            for header, y, x in live()
                            if top < y < fields and left < x < right
                        ]

                    def covered():
                        top, left, right, fields = window()
                        return [
                            (y, x)
                            for y, x in terminal.stream.frame_positions[frames:]
                            if top < y < fields and left < x < right
                        ]

                    if protocol == "kitty":
                        self.settled(terminal, lambda: len(preview()) >= 2, seconds=10)
                        pictures = sorted(preview(), key=lambda p: p[0][0])
                        (avatar, ay, _), (banner, by, bx) = pictures[0], pictures[-1]
                        top, left, right, fields = window()
                        # The wide banner sits above the square avatar, both inside the
                        # window and above the first field.
                        # The banner takes the whole width between the window's margins.
                        self.assertGreaterEqual(banner[0], right - left - 6, pictures)
                        self.assertLessEqual(avatar[0], 8, pictures)
                        self.assertLessEqual(avatar[1], 3, pictures)
                        self.assertLess(by + banner[1], ay + 1, pictures)
                        self.assertLessEqual(ay + avatar[1], fields, pictures)
                        self.assertLessEqual(bx + banner[0], right - 1, pictures)
                        # History imagery beside the window stays drawn.
                        self.assertTrue(
                            [
                                1
                                for header, y, x in live()
                                if x + self.placement_dimensions(header)[0] <= left or x >= right
                            ],
                            "\n".join(terminal.screen.display),
                        )
                    else:
                        self.settled(terminal, lambda: len(covered()) >= 2, seconds=10)
                    # Resizing with the window open places the previews again.
                    frames = len(terminal.stream.frame_positions)
                    terminal.resize(40, 150)
                    self.wait(terminal, "Seu perfil em")
                    if protocol == "kitty":
                        self.settled(terminal, lambda: len(preview()) >= 2, seconds=10)
                    else:
                        self.settled(terminal, lambda: len(covered()) >= 1, seconds=10)
                    # Closing the window removes the previews.
                    terminal.send("\x1b")
                    self.settled(terminal, lambda: "Configurações" not in self.screen(terminal))
                    if protocol == "kitty":
                        self.settled(
                            terminal,
                            lambda: (
                                not any(
                                    y > 8 and 38 <= x < 112 and self.placement_dimensions(h)[0] > 40
                                    for h, y, x in live()
                                )
                            ),
                            seconds=10,
                        )
                finally:
                    self.assertTrue(terminal.close())
                    helper.doCleanups()
                    helper.tearDown()

    def test_banner_failure_retries_only_after_explicit_profile_refresh(self):
        with self.fixture() as server:
            server.banner_status = 503
            helper = media.MediaTerminal()
            terminal = helper.open(server, protocol="kitty", size=(40, 150))
            try:
                terminal.send("\x15/bob\n")
                self.wait(terminal, "Membros (1)")
                terminal.send("\n")
                self.wait(terminal, "@bob")
                self.settled(
                    terminal, lambda: sum("/media/" in path for _, path, *_ in server.requests) == 1
                )
                self.wait(terminal, "Banner indisponível")
                server.banner_status = None
                terminal.send("\x12")
                self.settled(
                    terminal, lambda: sum("/media/" in path for _, path, *_ in server.requests) == 2
                )
                self.wait(terminal, "@bob")
            finally:
                self.assertTrue(terminal.close())
                helper.doCleanups()
                helper.tearDown()

    def test_drawer_avatars_remain_square_with_tall_terminal_cells(self):
        for protocol in protocols("kitty", "sixel", "iterm2"):
            with self.subTest(protocol=protocol), self.fixture() as server:
                helper = media.MediaTerminal()
                helper.include_icons = True
                terminal = helper.open(server, protocol=protocol, size=(44, 180))
                try:
                    terminal.send("\x1b[6;25;11t\x15/bob\n")
                    self.wait(terminal, "Membros (1)")

                    def avatars():
                        return [
                            i
                            for i, (y, x) in enumerate(terminal.stream.frame_positions)
                            if x == 151 and y > 6
                        ]

                    self.settled(terminal, lambda: bool(avatars()))
                    index = avatars()[-1]
                    frame = (
                        terminal.stream.kitty_frames[index][0]
                        if protocol == "kitty"
                        else terminal.stream.frames[index]
                    )
                    width, height = media.raster_dimensions(protocol, frame)
                    self.assertLessEqual(width, 33)
                    # Kitty/iTerm2 pad the canvas to full terminal cells. The
                    # 4:3 red avatar must keep its full aspect inside that canvas.
                    if protocol == "sixel":
                        self.assertEqual(width, height)
                    else:
                        if protocol == "kitty":
                            pixels = terminal.stream.kitty_frames[index][1]
                            stride = 4
                        else:
                            payload = base64.b64decode(frame.split(b":", 1)[1][:-1])
                            with tempfile.TemporaryDirectory(prefix="papo-avatar-iterm-") as folder:
                                image = Path(folder, "avatar.tiff")
                                image.write_bytes(payload)
                                decoded = subprocess.run(
                                    [
                                        media.FFMPEG,
                                        "-v",
                                        "error",
                                        "-i",
                                        str(image),
                                        "-f",
                                        "rawvideo",
                                        "-pix_fmt",
                                        "rgb24",
                                        "-threads",
                                        "1",
                                        "pipe:1",
                                    ],
                                    capture_output=True,
                                    check=False,
                                )
                            self.assertEqual(decoded.returncode, 0, decoded.stderr.decode())
                            pixels = decoded.stdout
                            stride = 3
                        red = [
                            (i // stride % width, i // stride // width)
                            for i in range(0, len(pixels), stride)
                            if pixels[i] > 200 and pixels[i + 1] < 40 and pixels[i + 2] < 40
                        ]
                        self.assertTrue(red)
                        red_width = max(x for x, _ in red) - min(x for x, _ in red) + 1
                        red_height = max(y for _, y in red) - min(y for _, y in red) + 1
                        self.assertAlmostEqual(red_width / red_height, 4 / 3, delta=0.12)
                        self.assertLessEqual(red_height, 33)
                    terminal.resize(36, 130)
                    self.wait(terminal, "Membros (1)")
                    terminal.send("\x15")
                    self.wait(terminal, "Conversar em #geral")
                finally:
                    self.assertTrue(terminal.close())
                    helper.doCleanups()
                    helper.tearDown()

    def test_light_and_ultralight_member_images_follow_application_mode(self):
        for mode in ("light", "ultralight"):
            with self.subTest(mode=mode), self.fixture() as server:
                helper = media.MediaTerminal()
                terminal = helper.open(server, sixel=False, size=(36, 130))
                try:
                    terminal.send("\x13")
                    self.wait(terminal, "Configurações")
                    terminal.send("\x1bOC\t" + "\x1bOB" * (1 if mode == "light" else 2) + "\n\t\n")
                    self.settled(terminal, lambda: "Configurações" not in self.screen(terminal))
                    baseline = len(server.requests)
                    terminal.send("\x15/bob\n")
                    self.wait(terminal, "Membros (1)")
                    terminal.send("\n")
                    self.wait(terminal, "@bob")
                    if mode == "light":
                        self.settled(
                            terminal,
                            lambda: any(
                                "/media/" in path for _, path, *_ in server.requests[baseline:]
                            ),
                        )
                    else:
                        self.assertFalse(
                            any(
                                "/media/" in path or "/profile_batch" in path
                                for _, path, *_ in server.requests[baseline:]
                            )
                        )
                    self.assertEqual(terminal.stream.frames, [])
                finally:
                    self.assertTrue(terminal.close())
                    helper.doCleanups()
                    helper.tearDown()


if __name__ == "__main__":
    test_main(
        2,
    )
