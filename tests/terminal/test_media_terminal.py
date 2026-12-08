"""Cards, authenticated media and libmpv through a PTY Sixel responder.

The responder verifies emitted protocol bytes and screen controls, not an
actual emulator's pixel composition. Actual terminal evidence is separate.
"""

from test_context import protocols, panels

from test_context import main as test_main
from terminal_media import FFMPEG, picture_frame_count


import base64
import gzip
import json
import re
from pathlib import Path
import subprocess
import tempfile
import threading
import time
from wcwidth import wcswidth

from history_mock import HistoryMock, STAMP, uuid  # noqa: E402 - path and test arguments are prepared above
from mock_server import ChunkedBody
from server_admin_mock import OTHER_OWNER, ServerAdminMock
from terminal_support import wait_for_screen  # noqa: E402 - path and test arguments are prepared above


import terminal_media as support


class MediaTerminal(support.MediaTerminal):
    def test_large_images_follow_history_and_modal_viewports(self):
        for protocol in protocols("sixel", "kitty", "iterm2"):
            for shape, content in self.large_images.items():
                embed = shape == "portrait"
                with (
                    self.subTest(protocol=protocol, shape=shape),
                    self.serve(content, "image/png", embed=embed) as server,
                ):
                    if embed:
                        server.messages[0]["embeds"] = [
                            {
                                "id": uuid(902),
                                "source_type": "link",
                                "title": "Link preview",
                                "thumbnail": {"mime_type": "image/png"},
                            }
                        ]
                    t = self.open(server, protocol=protocol)
                    try:
                        self.wait_frames(t)
                        t.resize(70, 220)
                        size = self.wait_raster(t, lambda w, h: w > 400 and h > 360)
                        if shape == "landscape":
                            self.assertTrue(1000 <= size[0] < 1008 and 500 <= size[1] < 516, size)
                        else:
                            self.assertEqual(size, (480, 720))
                            self.assertAlmostEqual(size[1] / size[0], 1.5, delta=0.05)
                        if protocol == "kitty":
                            t.read(0.1)
                            placement = t.stream.placements[-1]
                            self.assertEqual(placement[b"y"], b"0")
                            self.assertLessEqual(int(placement[b"h"]), 720)
                            self.assertAlmostEqual(
                                int(placement[b"h"]) / int(placement[b"w"]),
                                0.5 if shape == "landscape" else 1.5,
                                delta=0.01,
                            )
                        count = len(t.stream.frames)
                        placements = len(t.stream.placements)
                        t.send("\ue00a\n")
                        self.wait(t, "[Info]")
                        if protocol == "kitty":
                            deadline = time.monotonic() + 10
                            while (
                                len(t.stream.placements) <= placements
                                and time.monotonic() < deadline
                            ):
                                t.read(0.03)
                            self.assertGreater(len(t.stream.placements), placements)
                        else:
                            self.wait_frames(t, count + 1)
                        modal_size = self.wait_raster(
                            t, lambda w, h: h > 720 if shape == "portrait" else w > 1008
                        )
                        self.assertAlmostEqual(
                            modal_size[1] / modal_size[0],
                            0.5 if shape == "landscape" else 1.5,
                            delta=0.05,
                        )
                        t.send("i")
                        self.wait(t, "Propriedades")
                        self.wait_raster(
                            t, lambda w, h: h > 720 if shape == "portrait" else w > 1008
                        )
                        t.resize(28, 100)
                        self.wait_raster(t, lambda w, h: 0 < h <= 256)
                        t.send("\x1b")
                        self.wait(t, "Conversar em #")
                        endpoint = "/embeds/" if embed else "/attachments/"
                        self.assertEqual(sum(endpoint in r[1] for r in server.requests), 1)
                    finally:
                        self.assertTrue(t.close())

    def test_history_height_cap_with_partial_terminal_cells(self):
        with self.serve(self.large_images["portrait"], "image/png") as server:
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                t.resize(70, 220)
                t.send("\x1b[6;25;11t")
                self.wait_raster(t, lambda w, h: 720 <= h <= 750 and 480 <= w <= 495)
                t.read(0.1)
                placement = t.stream.placements[-1]
                self.assertEqual((int(placement[b"w"]), int(placement[b"h"])), (480, 720))
                self.assertEqual(placement[b"y"], b"0")
                # Compressed Kitty rasters retain exactly the visible pixels,
                # including when a terminal cell would require extra padding.
                self.assertEqual(self.raster_size(t), (480, 720))
            finally:
                self.assertTrue(t.close())

    def test_gif_plays_inline_at_native_size_without_attachment_metadata(self):
        for protocol in protocols("sixel", "kitty", "iterm2"):
            with (
                self.subTest(protocol=protocol),
                tempfile.TemporaryDirectory() as directory,
                self.serve(self.animated_gif, "image/gif") as server,
            ):
                server.messages[0]["attachments"][0]["thumbnail_id"] = uuid(999)
                t = self.open(server, protocol=protocol, environment={"TMPDIR": directory})
                try:
                    self.wait_frames(t, 4)
                    t.read(0.1)
                    display = "\n".join(t.screen.display)
                    for metadata in (
                        "Anexo:",
                        "Tipo: image/gif",
                        "Moderação:",
                        "[Imagem]",
                        "Fixture",
                    ):
                        self.assertNotIn(metadata, display)
                    self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                    self.assertTrue(
                        any(r[1].endswith("/attachments/" + uuid(901)) for r in server.requests)
                    )
                    if protocol == "kitty":
                        self.assertEqual(
                            len({header[b"i"] for header, _ in t.stream.kitty_frames}), 1
                        )
                        self.assertTrue(
                            all(
                                int(header[b"s"]) == 16 and int(header[b"v"]) == 12
                                for header, _ in t.stream.kitty_frames
                            )
                        )
                        # Require distinct red/blue frames without assuming
                        # full intensity in the graphic encoder's output.
                        self.assertTrue(
                            any(
                                pixels[0] > 128 and pixels[2] < 25
                                for _, pixels in t.stream.kitty_frames
                            )
                        )
                        self.assertTrue(
                            any(
                                pixels[2] > 128 and pixels[0] < 25
                                for _, pixels in t.stream.kitty_frames
                            )
                        )
                        self.assertTrue(
                            all(
                                p[b"c"] == b"0" and p[b"r"] == b"0" and p[b"h"] == b"12"
                                for p in t.stream.placements
                            )
                        )
                    t.click(5, 4)
                    self.wait(t, "Conteúdo do outro canal")
                    t.read(0.15)
                    frames = len(t.stream.frames)
                    t.read(0.4)
                    self.assertEqual(len(t.stream.frames), frames)
                    self.assertFalse(t.stream.live_ids)
                finally:
                    self.assertTrue(t.close())
                self.assertEqual(list(Path(directory).iterdir()), [])

    def test_supported_image_formats_emit_sixel_and_cleanup(self):
        for ext, mime in [
            ("png", "image/png"),
            ("jpg", "image/jpeg"),
            ("webp", "image/webp"),
            ("gif", "image/gif"),
        ]:
            with (
                self.subTest(ext=ext),
                tempfile.TemporaryDirectory() as directory,
                self.serve(self.images[ext], mime) as server,
            ):
                t = self.open(server, environment={"TMPDIR": directory})
                try:
                    self.wait_frames(t)
                    self.assertTrue(
                        any(r[1].endswith("/attachments/" + uuid(901)) for r in server.requests)
                    )
                    self.assertNotIn("?62;4;22c", "\n".join(t.screen.display))
                    self.assertNotIn(b"Synthetic!123", t.output)
                    t.send("Rascunho")
                    cursor = (t.screen.cursor.y, t.screen.cursor.x)
                    t.send("\x1b[<64;40;12M")
                    self.assertEqual((t.screen.cursor.y, t.screen.cursor.x), cursor)
                finally:
                    self.assertTrue(t.close())
                self.assertEqual(list(Path(directory).iterdir()), [])

    def test_no_graphics_protocol_uses_chafa_fallback(self):
        with self.serve(self.images["png"], "image/png") as server:
            t = self.open(server, sixel=False)
            try:
                deadline = time.monotonic() + 5
                while (
                    not any("/attachments/" in r[1] for r in server.requests)
                    and time.monotonic() < deadline
                ):
                    t.read(0.03)
                self.assertTrue(any("/attachments/" in r[1] for r in server.requests))
                t.send("Draft with Chafa")
                self.wait(t, "Draft with Chafa")
                self.assertEqual(t.stream.frames, [])
            finally:
                self.assertTrue(t.close())

    def show_spoiler(self, terminal):
        self.wait(terminal, "[ Mostrar ]")
        for row, line in enumerate(terminal.screen.display):
            if "[ Mostrar ]" in line:
                terminal.click(row, wcswidth(line[: line.index("[ Mostrar ]")]) + 1)
                return
        self.fail("Missing [ Mostrar ]")

    def attachment_requests(self, server):
        return sum("/attachments/" in r[1] for r in server.requests)

    def test_spoiler_media_is_neither_requested_nor_drawn_until_shown(self):
        for protocol in protocols("sixel", "kitty", "iterm2"):
            for mime, content in (("image/png", self.images["png"]), ("video/mp4", self.video)):
                with (
                    self.subTest(protocol=protocol, mime=mime),
                    self.serve(content, mime, name="the-ending") as server,
                ):
                    server.messages[0]["attachments"][0]["spoiler"] = True
                    t = self.open(server, protocol=protocol)
                    try:
                        self.wait(t, "[ Mostrar ]")
                        # Even a video's automatic cover waits for the reader.
                        t.read(1)
                        self.assertEqual(self.attachment_requests(server), 0)
                        self.assertEqual(t.stream.frames, [])
                        self.assertNotIn("the-ending", "\n".join(t.screen.display))
                        self.show_spoiler(t)
                        self.wait_frames(t)
                        self.assertTrue(
                            any(r[1].endswith("/attachments/" + uuid(901)) for r in server.requests)
                        )
                        self.assertNotIn("[ Mostrar ]", "\n".join(t.screen.display))
                    finally:
                        self.assertTrue(t.close())

    def test_spoiler_image_waits_for_the_reader_with_chafa_characters(self):
        with self.serve(self.images["png"], "image/png", name="the-ending") as server:
            server.messages[0]["attachments"][0]["spoiler"] = True
            t = self.open(server, sixel=False)
            try:
                self.wait(t, "[ Mostrar ]")
                t.read(1)
                self.assertEqual(self.attachment_requests(server), 0)
                self.show_spoiler(t)
                self.settled(t, lambda: self.attachment_requests(server) == 1)
                self.assertEqual(t.stream.frames, [])
            finally:
                self.assertTrue(t.close())

    def test_kitty_image_formats_use_graphics_pixels_and_delete_on_switch(self):
        for ext, mime in [
            ("png", "image/png"),
            ("jpg", "image/jpeg"),
            ("webp", "image/webp"),
            ("gif", "image/gif"),
        ]:
            with self.subTest(ext=ext), self.serve(self.images[ext], mime) as server:
                t = self.open(server, protocol="kitty")
                try:
                    self.wait_frames(t)
                    self.assertEqual(set(t.stream.protocols), {"kitty"})
                    header, pixels = t.stream.kitty_frames[-1]
                    self.assertEqual(header[b"f"], b"24")
                    self.assertEqual(header[b"o"], b"z")
                    self.assertEqual(header[b"q"], b"2")
                    self.assertEqual(len(pixels), int(header[b"s"]) * int(header[b"v"]) * 4)
                    self.assertGreater(pixels[0], 230)
                    self.assertLess(pixels[1], 25)
                    self.assertLess(pixels[2], 25)
                    self.assertNotIn("OK", "\n".join(t.screen.display))
                    live = t.stream.live_ids.copy()
                    self.assertTrue(live)
                    t.click(5, 4)
                    self.wait(t, "Conteúdo do outro canal")
                    self.assertFalse(t.stream.live_ids)
                    self.assertTrue(live.issubset(t.stream.deleted_ids))
                finally:
                    self.assertTrue(t.close())

    SVG = (
        b'<svg xmlns="http://www.w3.org/2000/svg" width="64" height="48" viewBox="0 0 64 48">'
        b'<rect width="64" height="48" fill="#ff0000"/></svg>'
    )

    def assert_red_center(self, terminal):
        header, pixels = terminal.stream.kitty_frames[-1]
        width, height = int(header[b"s"]), int(header[b"v"])
        channels = len(pixels) // (width * height)
        center = (height // 2 * width + width // 2) * channels
        self.assertGreater(pixels[center], 230)
        self.assertLess(pixels[center + 1], 25)
        self.assertLess(pixels[center + 2], 25)

    def test_large_phone_photo_is_reduced_instead_of_refused(self):
        with self.serve(self.photo_image, "image/jpeg", name="foto.jpg") as server:
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                self.assert_red_center(t)
                self.assertNotIn("Imagem inválida", "\n".join(t.screen.display))
            finally:
                self.assertTrue(t.close())

    def test_svg_attachments_render_from_the_types_the_server_sniffs(self):
        # Go's http.DetectContentType has no SVG signature: the backend stores
        # XML, plain text or HTML depending on how the document starts.
        declared = b'<?xml version="1.0" encoding="UTF-8"?>\n' + self.SVG
        for name, mime, content in (
            ("logo.svg", "text/xml; charset=utf-8", declared),
            ("logo.svg", "text/plain; charset=utf-8", self.SVG),
            ("desenho.svg", "text/html; charset=utf-8", b"<!-- Inkscape -->" + self.SVG),
            ("logo.svg", "image/svg+xml", declared),
            ("logo.svgz", "application/x-gzip", gzip.compress(declared)),
        ):
            with (
                self.subTest(mime=mime, name=name),
                self.serve(content, mime, name=name) as server,
            ):
                t = self.open(server, protocol="kitty")
                try:
                    self.wait_frames(t)
                    self.assert_red_center(t)
                    self.assertEqual(self.raster_size(t), (64, 48))
                    self.assertNotIn("Anexo", "\n".join(t.screen.display))
                finally:
                    self.assertTrue(t.close())

    def test_svg_enlarges_sharply_in_the_viewer_and_falls_back_to_chafa(self):
        with self.serve(self.SVG, "text/plain; charset=utf-8", name="logo.svg") as server:
            t = self.open(server, protocol="kitty", size=(40, 120))
            try:
                self.wait_frames(t)
                frames = len(t.stream.frames)
                t.send("\ue00a\n")
                self.wait(t, "Imagem")
                self.wait_frames(t, frames + 1)
                # A vector is drawn again at the viewer size, not stretched.
                width, height = self.wait_raster(t, lambda w, h: w > 128)
                self.assertAlmostEqual(width / height, 64 / 48, delta=0.05)
                self.assert_red_center(t)
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())
            t = self.open(server, sixel=False)
            try:
                self.wait(t, "Conversar em #geral")
                deadline = time.monotonic() + 5
                while (
                    sum("/attachments/" in r[1] for r in server.requests) < 2
                    and time.monotonic() < deadline
                ):
                    t.read(0.05)
                t.read(0.5)
                self.assertNotIn("Imagem inválida", "\n".join(t.screen.display))
                self.assertEqual(t.stream.frames, [])
            finally:
                self.assertTrue(t.close())

    def test_svg_never_fetches_external_references(self):
        with self.serve(b"", "text/xml; charset=utf-8", name="logo.svg") as server:
            inner = server.api_handler
            document = (
                b'<svg xmlns="http://www.w3.org/2000/svg" '
                b'xmlns:xlink="http://www.w3.org/1999/xlink" width="64" height="48">'
                b'<rect width="64" height="48" fill="#ff0000"/>'
                b'<image width="8" height="8" href="' + server.url.encode() + b'/leak.png"/>'
                b'<image width="8" height="8" xlink:href="file:///etc/hostname"/>'
                b'<use href="' + server.url.encode() + b'/sprite.svg#a"/>'
                b"</svg>"
            )

            def route(method, path, body):
                if "/attachments/" in path:
                    return 200, document, None, None, "text/xml; charset=utf-8"
                return inner(method, path, body)

            server.api_handler = route
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                self.assert_red_center(t)
                t.read(0.5)
                paths = [r[1] for r in server.requests]
                self.assertFalse([p for p in paths if "leak" in p or "sprite" in p], paths)
            finally:
                self.assertTrue(t.close())

    def test_invalid_svg_shows_an_error_instead_of_a_picture(self):
        with self.serve(b"<svg><rect", "text/plain; charset=utf-8", name="quebrado.svg") as server:
            t = self.open(server, protocol="kitty")
            try:
                self.wait(t, "Imagem inválida, grande demais")
                self.assertEqual(t.stream.kitty_frames, [])
            finally:
                self.assertTrue(t.close())

    def test_f7_selects_attachment_with_arrows_and_right_click_occludes_media(self):
        with self.serve(self.images["png"], "image/png") as server:
            item = dict(
                server.messages[0]["attachments"][0],
                id=uuid(903),
                original_file_name="Second image",
            )
            server.messages[0]["attachments"].append(item)
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(
                    t
                )  # Identical bytes share one encoded image across two placements.
                t.send("Draft preserved\ue00a")
                self.wait(t, "Mídia 1/2")
                self.assertNotIn("Escolha uma mídia", "\n".join(t.screen.display))
                t.send("\x1bOC")
                self.wait(t, "Mídia 2/2")
                t.send("\n")
                self.wait(t, "[Info]")
                self.wait(t, "Second image")
                t.send("\x1b")
                self.wait(t, "Mídia 2/2")
                t.send("\x1b")
                self.wait(t, "Draft preserved")
                y, x = t.stream.placement_positions[-1]
                visible = t.stream.live_placements.copy()
                t.send(f"\x1b[<2;{x + 1};{y + 1}M\x1b[<2;{x + 1};{y + 1}m")
                self.wait(t, "Responder")
                self.assertTrue(
                    visible - t.stream.live_placements, "Menu must cover overlapping images"
                )
                t.send("\x1b")
                self.wait(t, "Draft preserved")
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(t.close())

    def test_graphical_unread_dot_is_a_small_circle_one_cell_wide(self):
        self.include_icons = True
        with self.serve(self.images["png"], "image/png") as server:
            server.channels.append(
                {
                    "id": uuid(78),
                    "name": "zebra",
                    "position": 6,
                    "topic": None,
                    "type": "text",
                    "last_message": {"id": uuid(7000), "author_id": uuid(21), "created_at": STAMP},
                    "last_read_message": None,
                }
            )
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                self.wait(t, "zebra")

                def red(pixels):
                    return [
                        i // 4
                        for i in range(0, len(pixels), 4)
                        if pixels[i] > 240 and pixels[i + 1] < 16 and pixels[i + 2] < 16
                    ]

                def dots():
                    return [
                        (header, pixels)
                        for header, pixels in t.stream.kitty_frames
                        if header[b"s"] == b"8" and header[b"v"] == b"16" and red(pixels)
                    ]

                wait_for_screen(t, lambda: dots(), "unread dot raster")
                header, pixels = dots()[-1]
                points = [(i % 8, i // 8) for i in red(pixels)]
                for axis, size in ((0, 8), (1, 16)):
                    low = min(p[axis] for p in points)
                    high = max(p[axis] for p in points)
                    # A small circle, centered in its single cell.
                    self.assertLessEqual(high - low + 1, 6, (axis, low, high))
                    self.assertLessEqual(abs(low - (size - 1 - high)), 1, (axis, low, high))
            finally:
                self.assertTrue(t.close())

    def test_graphical_server_badge_is_inside_tab_delimiters(self):
        from history_mock import CHANNEL

        self.include_icons = True
        for protocol in protocols("kitty", "sixel", "iterm2"):
            with (
                self.subTest(protocol=protocol),
                self.serve(self.images["png"], "image/png") as server,
            ):
                original = server.api_handler

                def route(method, path, body):
                    if method == "GET" and path.split("?")[0].endswith("/notifications"):
                        return 200, dict(
                            notifications=[
                                dict(
                                    id=uuid(8000 + i),
                                    message_id=uuid(9999 + i),
                                    channel_id=CHANNEL,
                                    author_id=uuid(21),
                                    message_content="@mention(<@" + uuid(1) + ">)"
                                    if i == 0
                                    else "Aviso",
                                    read=False,
                                    created_at=STAMP,
                                )
                                for i in range(99, -1, -1)
                            ],
                            has_more=True,
                        )
                    return original(method, path, body)

                server.api_handler = route
                t = self.open(server, protocol=protocol)
                try:
                    self.wait_frames(t)
                    self.wait(t, "[Comunidade ❶ ]")
                    self.assertNotIn("+", t.screen.display[0].split("]", 1)[0])
                    if protocol == "kitty":

                        def badges():
                            return [
                                (header, pixels)
                                for (header, pixels), position in zip(
                                    t.stream.kitty_frames, t.stream.frame_positions
                                )
                                if position[0] == 0
                                and header[b"v"] == b"16"
                                and any(
                                    min(pixels[i : i + 3]) > 230 for i in range(0, len(pixels), 4)
                                )
                            ]

                        deadline = time.monotonic() + 8
                        while not badges() and time.monotonic() < deadline:
                            t.read(0.03)
                        self.assertTrue(badges())
                        header, pixels = badges()[-1]
                        width, height = int(header[b"s"]), int(header[b"v"])
                        self.assertEqual((width, height), (16, 16))
                        red = [
                            (i // 4 % width, i // 4 // width)
                            for i in range(0, len(pixels), 4)
                            if pixels[i] > 240 and pixels[i + 1] < 16 and pixels[i + 2] < 16
                        ]
                        self.assertTrue(red)
                        for axis, size in ((0, width), (1, height)):
                            low = min(p[axis] for p in red)
                            high = max(p[axis] for p in red)
                            self.assertLessEqual(abs(low - (size - 1 - high)), 1)
                        self.assertTrue(
                            any(min(pixels[i : i + 3]) > 230 for i in range(0, len(pixels), 4)),
                            "Badge count must be visible inside the circle",
                        )
                        white = [
                            (i // 4 % width, i // 4 // width)
                            for i in range(0, len(pixels), 4)
                            if min(pixels[i : i + 3]) > 230
                        ]
                        for axis, size in ((0, width), (1, height)):
                            low = min(p[axis] for p in white)
                            high = max(p[axis] for p in white)
                            self.assertLessEqual(
                                abs(low - (size - 1 - high)),
                                1,
                                "Mention number must be centered inside the badge",
                            )

                        def tab_placements():
                            return sum(
                                position[0] == 0 for position in t.stream.placement_positions
                            )

                        # The badge drawn for the focused tabs is sent once; the terminal keeps
                        # its pixels, so focusing the tabs again places it without sending them.
                        before = tab_placements()
                        t.click(0, t.screen.display[0].index("Comunidade") + 1)
                        self.wait(t, "Foco: Servidores")
                        deadline = time.monotonic() + 8
                        while tab_placements() <= before and time.monotonic() < deadline:
                            t.read(0.03)
                        self.assertGreater(tab_placements(), before)
                        server_occurrences = {
                            int(p[b"p"])
                            for p, position in zip(
                                t.stream.placements, t.stream.placement_positions
                            )
                            if position[0] == 1
                        }
                        for occurrence in server_occurrences:
                            self.assertLessEqual(
                                sum(p == occurrence for _, p in t.stream.live_placements),
                                1,
                                "Replacing a shared image must retire its previous Kitty placement",
                            )
                    t.resize(40, 120)
                    self.wait(t, "[Comunidade ❶ ]")
                finally:
                    self.assertTrue(t.close())

    def test_notification_target_stays_centered_after_delayed_media_above_it_loads(self):
        from history_mock import CHANNEL

        for protocol in protocols("kitty", "sixel", "iterm2"):
            with (
                self.subTest(protocol=protocol),
                self.serve(self.tall_image, "image/png") as server,
            ):
                attachments = server.messages[0]["attachments"]
                server.count = 60
                server.messages = [server.message(i) for i in range(1, 61)]
                target = server.messages[29]
                server.messages[28]["attachments"] = attachments
                original = server.api_handler
                requested, release = threading.Event(), threading.Event()

                def route(method, path, body):
                    if method == "GET" and path.split("?")[0].endswith("/notifications"):
                        return 200, dict(
                            notifications=[
                                dict(
                                    id=uuid(8000),
                                    message_id=target["id"],
                                    channel_id=CHANNEL,
                                    author_id=target["author_id"],
                                    message_content="Destino com mídia tardia",
                                    read=False,
                                    created_at=STAMP,
                                )
                            ],
                            has_more=False,
                        )
                    if path.split("?")[0].endswith("/read_notification"):
                        return 200, dict(updated=1)
                    if "/attachments/" in path:
                        requested.set()
                        server.withhold(5, release)
                    return original(method, path, body)

                server.api_handler = route
                terminal = self.open(server, protocol=protocol, size=(32, 100))
                try:
                    terminal.send("\x04")
                    self.wait(terminal, "Destino com mídia tardia")
                    terminal.send("\n")
                    self.wait(terminal, "Detalhes da notificação")
                    terminal.send("\n")
                    self.wait(terminal, target["content"])
                    deadline = time.monotonic() + 4
                    while not requested.is_set() and time.monotonic() < deadline:
                        terminal.read(0.03)
                    self.assertTrue(requested.is_set())
                    row = next(
                        i
                        for i, line in enumerate(terminal.screen.display)
                        if target["content"] in line
                    )
                    self.assertLessEqual(abs(row - 15), 2)
                    release.set()
                    self.wait_frames(terminal)
                    terminal.read(0.3)
                    row = next(
                        i
                        for i, line in enumerate(terminal.screen.display)
                        if target["content"] in line
                    )
                    self.assertLessEqual(
                        abs(row - 15), 2, "Decoded media must not push the target down"
                    )
                    terminal.resize(40, 120)
                    terminal.read(0.3)
                    row = next(
                        i
                        for i, line in enumerate(terminal.screen.display)
                        if target["content"] in line
                    )
                    self.assertLessEqual(abs(row - 19), 2)
                    self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                finally:
                    release.set()
                    self.assertTrue(terminal.close())

    def test_floating_panels_preserve_uncovered_attachment_pixels(self):
        for protocol in protocols("kitty", "sixel", "iterm2"):
            for key, title in panels(
                ("\x13", "Configurações"),
                ("\x07", "Ajuda do contexto"),
                ("\x1f", "Ajuda global"),
                ("\x0b", "Ir para conversa"),
                ("\x0f", "Anexar arquivos"),
                ("attachment-remove", "Remover anexo?"),
                ("\x05", "Emojis · Esc voltar"),
                ("\ue00aE", "Quem reagiu"),
                ("@", "Menções"),
                ("\x04", "Notificações"),
                ("\x06", "Buscar mensagens no servidor"),
                ("\x06\t\t\n", "Filtros da busca"),
                ("\x02", "Mensagens fixadas"),
                ("\x02", "Detalhes da mensagem"),
                ("\x02", "Ir para mensagem"),
                # Message menu, down to Ver perfil, the last content item.
                (
                    "\ue00am\x1bOB\x1bOB\x1bOB\x1bOB\x1bOB\n",
                    "Perfil do membro",
                ),
            ):
                with (
                    self.subTest(protocol=protocol, modal=title),
                    self.serve(self.large_images["landscape"], "image/png") as server,
                ):
                    parent = server.api_handler

                    def route(method, path, body):
                        if (
                            title == "Ir para mensagem"
                            and "order=asc" in path
                            and "/messages?" in path
                        ):
                            server.withhold(0.8)
                            return 503, None
                        if method == "GET" and path.split("?")[0].endswith("/pinned"):
                            return 200, dict(
                                channel_id=server.messages[0]["channel_id"],
                                pinned=[dict(server.messages[0], id=uuid(99), attachments=[])]
                                if title == "Ir para mensagem"
                                else server.messages[:1],
                            )
                        if method == "GET" and path.split("?")[0].endswith("/reactions"):
                            return 200, {
                                "message_id": server.messages[0]["id"],
                                "reactions": [],
                                "has_more": False,
                            }
                        if method == "GET" and path.split("?")[0].endswith("/users"):
                            return 200, dict(
                                users=[
                                    dict(
                                        id=uuid(21 + i),
                                        username=f"member{i}",
                                        nickname=None,
                                        created_at=STAMP,
                                    )
                                    for i in range(8)
                                ],
                                has_more=False,
                            )
                        return parent(method, path, body)

                    server.api_handler = route
                    t = self.open(server, protocol=protocol, size=(48, 160))
                    try:
                        self.wait_raster(t, lambda w, h: w > 600 and h > 300)
                        if key == "attachment-remove":
                            t.send("\x0f")
                            self.wait(t, "Anexar arquivos")
                            t.send("\x03" + str(Path(self.assets.name) / "landscape.png") + "\n")
                            self.wait(t, "landscape.png 🗙]")
                            self.wait_raster(t, lambda w, h: w > 600 and h > 300)
                        send = "\x1b[Z\n" if key == "attachment-remove" else key
                        if title == "Perfil do membro":
                            # The message menu may crop the attachment too. Let
                            # its frames arrive first, so only the profile's
                            # crops are checked against the profile below.
                            t.send(send[:-1])
                            self.wait(t, "Ver perfil")
                            # The list's unread dots share the raster queue, so
                            # the menu's crop can follow them by half a second.
                            frames = -1
                            deadline = time.monotonic() + 5
                            while frames != len(t.stream.frames) and time.monotonic() < deadline:
                                frames = len(t.stream.frames)
                                t.read(1.0)
                            send = send[-1]
                        first_frame = len(t.stream.frames)
                        first_placement = len(t.stream.placements)
                        t.send(send)
                        if title in ("Detalhes da mensagem", "Ir para mensagem"):
                            self.wait(t, "1 resultado(s)")
                            t.send("\n")
                            if title == "Ir para mensagem":
                                self.wait(t, "Detalhes da mensagem")
                                t.send("\n")
                        self.wait(t, title)
                        if title == "Menções":
                            self.wait(t, "@member7")
                        display = t.screen.display
                        top = next(i for i, line in enumerate(display) if title in line)
                        if title in (
                            "Configurações",
                            "Notificações",
                            "Perfil do membro",
                            "Ajuda do contexto",
                            "Ajuda global",
                            "Ir para conversa",
                            "Remover anexo?",
                            "Buscar mensagens no servidor",
                            "Filtros da busca",
                            "Mensagens fixadas",
                            "Detalhes da mensagem",
                            "Ir para mensagem",
                        ):
                            top -= 1  # Its title is inside the frame.
                        title_x = wcswidth(
                            next(line for line in display if title in line).split(title)[0]
                        )
                        left = next(
                            x
                            for x in range(title_x, -1, -1)
                            if t.screen.buffer[top][x].data in ("l", "┌")
                        )
                        right = (
                            next(
                                x
                                for x in range(title_x, t.screen.columns)
                                if t.screen.buffer[top][x].data in ("k", "┐")
                            )
                            + 1
                        )
                        # A PTY read can stop after the title, before ncurses
                        # has delivered the bottom border of the same frame.
                        bottom = None
                        deadline = time.monotonic() + 8
                        while bottom is None and time.monotonic() < deadline:
                            bottom = next(
                                (
                                    y
                                    for y in range(top + 1, t.screen.lines)
                                    if t.screen.buffer[y][left].data in ("m", "└")
                                    and t.screen.buffer[y][right - 1].data in ("j", "┘")
                                ),
                                None,
                            )
                            if bottom is None:
                                t.read(0.03)
                        self.assertIsNotNone(bottom, "\n".join(t.screen.display))
                        bottom += 1

                        def background_parts():
                            if protocol == "kitty":
                                dimensions = {
                                    int(h[b"i"]): (int(h[b"s"]), int(h[b"v"]))
                                    for h, _ in t.stream.kitty_frames
                                }
                                images = [
                                    (dimensions.get(int(p[b"i"]), (0, 0)), position)
                                    for p, position in zip(
                                        t.stream.placements[first_placement:],
                                        t.stream.placement_positions[first_placement:],
                                    )
                                    if (int(p[b"i"]), int(p[b"p"])) in t.stream.live_placements
                                ]
                            else:
                                images = [
                                    (self.raster_size(t, i), t.stream.frame_positions[i])
                                    for i in range(first_frame, len(t.stream.frames))
                                ]
                            return [
                                (size, point)
                                for size, point in images
                                if max(size) > 64 and not (size[0] > 600 and size[1] > 300)
                            ]

                        deadline = time.monotonic() + 10
                        while not background_parts() and time.monotonic() < deadline:
                            t.read(0.03)
                        parts = background_parts()
                        self.assertTrue(
                            parts, "Uncovered attachment pixels disappeared behind the modal"
                        )
                        for (w, h), (y, x) in parts:
                            rows, columns = (h + 15) // 16, (w + 7) // 8
                            self.assertTrue(
                                y + rows <= top or y >= bottom or x + columns <= left or x >= right,
                                (
                                    protocol,
                                    title,
                                    (y, x, rows, columns),
                                    (top, left, bottom, right),
                                ),
                            )
                        if title in (
                            "Configurações",
                            "Menções",
                            "Notificações",
                            "Ajuda do contexto",
                            "Ajuda global",
                            "Anexar arquivos",
                            "Remover anexo?",
                            "Buscar mensagens no servidor",
                            "Filtros da busca",
                            "Mensagens fixadas",
                            "Detalhes da mensagem",
                            "Ir para mensagem",
                        ):
                            active_title = title
                            if title == "Configurações":
                                t.send("\x1bOC" * 3)
                                self.wait(t, "Entrada:")
                                # Atalhos and its command menu stay inside the
                                # same frame, like every other section.
                                t.send("\x1bOC" * 2 + "\x1bOB" + "canal ou DM" + "\x1bOB\r")
                                self.wait(t, "Definir tecla")
                                if protocol == "kitty":
                                    self.assertTrue(background_parts())
                                t.send("\x1b")
                                self.wait(t, "Enter altera a função selecionada")
                            if title == "Notificações":
                                # Search, keyboard filter/date controls and clearing
                                # the query must preserve the same exposed pixels.
                                t.send("sem resultado\t\x1bOC\n")
                                self.wait(t, "Selecionar canal")
                                t.send("geral")
                                self.wait(t, "# geral")
                                if protocol == "kitty":
                                    self.assertTrue(background_parts())
                                t.send("\x1b\x1bOC\n")
                                self.wait(t, "Selecionar DM")
                                if protocol == "kitty":
                                    self.assertTrue(background_parts())
                                t.send("\x1b\x1bOA\x03\t\n")
                                active_title = "Selecionar DM"
                                self.wait(t, active_title)
                                if protocol == "kitty":
                                    self.assertTrue(background_parts())
                            t.send("\x12")
                            self.wait(t, active_title)
                            if protocol == "kitty":
                                self.assertTrue(background_parts())
                            first_frame = len(t.stream.frames)
                            first_placement = len(t.stream.placements)
                            t.resize(44, 144)
                            self.wait(t, active_title)
                            deadline = time.monotonic() + 10
                            while not background_parts() and time.monotonic() < deadline:
                                t.read(0.03)
                            self.assertTrue(background_parts(), "Image disappeared after resize")
                            if title == "Notificações":
                                t.send("\x1b")
                                self.wait(t, title)
                        if title == "Ir para mensagem":
                            t.send("\x1b")
                            self.wait(t, "Detalhes da mensagem")
                        if title in ("Detalhes da mensagem", "Ir para mensagem"):
                            t.send("\x1b")
                            self.wait(t, "Mensagens fixadas")
                        if title == "Filtros da busca":
                            t.send("\x1b")
                            self.wait(t, "Buscar mensagens no servidor")
                        placed = len(t.stream.placements)
                        t.send("\x1b")
                        if protocol == "kitty":
                            # The terminal kept the picture's pixels: it is placed again whole.
                            wait_for_screen(
                                t,
                                lambda: any(
                                    int(p[b"w"]) > 600
                                    and int(p[b"h"]) > 300
                                    and int(p[b"i"]) in t.stream.live_ids
                                    for p in t.stream.placements[placed:]
                                ),
                                "The picture was not placed whole again",
                            )
                        else:
                            self.wait_raster(t, lambda w, h: w > 600 and h > 300)
                        self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                    finally:
                        self.assertTrue(t.close())

    def test_settings_preserve_history_avatars_and_inline_icons(self):
        # Settings is a floating panel: only the cells it covers may disappear.
        # This covers the avatar and inline-icon paths that attachments do not.
        for protocol in protocols("kitty", "sixel", "iterm2"):
            with self.subTest(protocol=protocol):
                self.panel_keeps_history_media(protocol, lambda t: t.send("\x13"), "Áudio")

    def test_server_settings_preserve_history_avatars_and_inline_icons(self):
        def open_panel(t):
            row = t.screen.display[0]
            column = wcswidth(row[: row.index("Comunidade")]) + 1
            t.send(f"\x1b[<2;{column + 1};1M\x1b[<2;{column + 1};1m")
            self.wait(t, "Configurações do servidor")
            t.send("\n")
            self.wait(t, "Configurações do servidor ·")

        for protocol in protocols("kitty", "sixel", "iterm2"):
            with self.subTest(protocol=protocol):
                # The wider panel needs room beside it for uncovered history.
                self.panel_keeps_history_media(
                    protocol, open_panel, "Auditoria", size=(60, 230), resized=(56, 210)
                )

    def test_server_settings_preview_the_selected_emoji_inside_the_panel(self):
        for protocol in protocols("kitty", "sixel", "iterm2"):
            with self.subTest(protocol=protocol), ServerAdminMock() as server:
                # Without other permissions, the panel opens on Emojis.
                server.set_owner(OTHER_OWNER)
                server.emojis[0]["image_blob"] = base64.b64encode(self.images["png"]).decode()
                self.include_icons = True
                t = self.open(server, protocol=protocol, size=(48, 160))
                try:
                    row = t.screen.display[0]
                    column = wcswidth(row[: row.index("Comunidade")]) + 1
                    t.send(f"\x1b[<2;{column + 1};1M\x1b[<2;{column + 1};1m")
                    self.wait(t, "Configurações do servidor")
                    t.send("\n")
                    self.wait(t, "< Emojis >")
                    self.wait(t, ":festa:")
                    display = t.screen.display
                    title = next(i for i, line in enumerate(display) if "Configurações do" in line)
                    y = next(i for i, line in enumerate(display) if ":festa:" in line)
                    x = wcswidth(display[y][: display[y].index(":festa:")])
                    frames = len(t.stream.frames)
                    t.click(y, x + 1)
                    self.wait(t, "Formato:")

                    def previews():
                        found = []
                        for i in range(frames, len(t.stream.frames)):
                            size = self.raster_size(t, i)
                            top, left = t.stream.frame_positions[i]
                            if size == (64, 64) and top > title and left > x + 8:
                                found.append((top, left))
                        return found

                    self.settled(t, lambda: bool(previews()), seconds=10)
                    heading = next(
                        i
                        for i, line in enumerate(t.screen.display)
                        if ":festa:" in line[x + 8 :] and "Formato" not in line
                    )
                    # Below the emoji's heading, in the form beside the list.
                    self.assertTrue(
                        any(top == heading + 1 for top, _ in previews()), (heading, previews())
                    )
                    self.assertNotIn("Carregando imagem", "\n".join(t.screen.display))
                finally:
                    self.assertTrue(t.close())

    def test_media_viewer_preserve_history_avatars_and_inline_icons(self):
        # The viewer floats over the history like the settings panels: the
        # avatars and emoji around it stay, as do the ones it does not cover.
        def select(t):
            # Selecting the message repaints it, and its emoji, before the viewer opens.
            t.send("\x1b\ue00a")
            self.wait(t, "Foco: Seleção")
            t.read(0.5)

        def open_viewer(t):
            t.send("\n")
            self.wait(t, "Mídia · Esc: voltar")

        for protocol in protocols("kitty", "sixel", "iterm2"):
            with self.subTest(protocol=protocol):
                self.panel_keeps_history_media(
                    protocol,
                    open_viewer,
                    "Esc: voltar",
                    title="Mídia · Esc",
                    border_title=True,
                    before_open=select,
                )

    def panel_keeps_history_media(
        self,
        protocol,
        open_panel,
        ready,
        size=(48, 160),
        resized=(44, 144),
        title="Configurações",
        border_title=False,
        before_open=None,
    ):
        avatar = base64.b64encode(self.images["png"]).decode()
        with self.serve(self.images["png"], "image/png") as server:
            server.messages[0]["content"] = "Mensagem com 😀"
            parent = server.api_handler

            def route(method, path, body):
                if path.split("?")[0].endswith("/users/profile_batch"):
                    return 200, {
                        "profiles": [
                            {
                                "id": user_id,
                                "avatar_blob": avatar,
                                "avatar_format": "PNG",
                            }
                            for user_id in body["ids"]
                        ]
                    }
                return parent(method, path, body)

            server.api_handler = route
            self.include_icons = True
            t = self.open(server, protocol=protocol, size=size)
            try:
                self.wait_frames(t)
                t.send("draft ")

                def history_images(first_frame=0, first_placement=0, *, live=False):
                    if protocol == "kitty":
                        dimensions = {
                            int(header[b"i"]): (int(header[b"s"]), int(header[b"v"]))
                            for header, _ in t.stream.kitty_frames
                        }
                        # Kitty placements survive text redraws. When a
                        # floating panel opens, retained placements are
                        # evidence that the uncovered pixels are still
                        # displayed; the client only re-sends moved ones.
                        start = 0 if live else first_placement
                        latest = {
                            (int(p[b"i"]), int(p[b"p"])): position
                            for p, position in zip(
                                t.stream.placements[start:],
                                t.stream.placement_positions[start:],
                            )
                        }
                        images = [
                            (dimensions.get(pair[0], (0, 0)), position)
                            for pair, position in latest.items()
                            if pair in t.stream.live_placements
                        ]
                    else:
                        images = [
                            (self.raster_size(t, i), t.stream.frame_positions[i])
                            for i in range(first_frame, len(t.stream.frames))
                        ]
                    return [
                        (size, position)
                        for size, position in images
                        if size in ((48, 48), (16, 16)) and position[0] > 2 and position[1] >= 24
                    ]

                self.settled(
                    t,
                    lambda: any(size == (48, 48) for size, _ in history_images()),
                    seconds=10,
                )
                before = history_images()
                self.assertTrue(
                    any(size == (48, 48) for size, _ in before),
                    "The history avatar did not load\n" + "\n".join(t.screen.display),
                )
                self.assertTrue(
                    any(size == (16, 16) for size, _ in before),
                    "The inline emoji icon did not load\n" + "\n".join(t.screen.display),
                )

                def settings_frame():
                    display = t.screen.display
                    title_row = next(i for i, line in enumerate(display) if title in line)
                    # The title is inside the frame; its top border is the
                    # row above.
                    top = title_row if border_title else title_row - 1
                    title_x = wcswidth(display[title_row].split(title)[0])
                    left = next(
                        x
                        for x in range(title_x, -1, -1)
                        if t.screen.buffer[top][x].data in ("l", "┌")
                    )
                    right = (
                        next(
                            x
                            for x in range(title_x, t.screen.columns)
                            if t.screen.buffer[top][x].data in ("k", "┐")
                        )
                        + 1
                    )
                    bottom = None
                    deadline = time.monotonic() + 8
                    while bottom is None and time.monotonic() < deadline:
                        bottom = next(
                            (
                                y
                                for y in range(top + 1, t.screen.lines)
                                if t.screen.buffer[y][left].data in ("m", "└")
                                and t.screen.buffer[y][right - 1].data in ("j", "┘")
                            ),
                            None,
                        )
                        if bottom is None:
                            t.read(0.03)
                    self.assertIsNotNone(bottom, "\n".join(t.screen.display))
                    return top, left, bottom + 1, right

                def assert_outside_modal(images, label):
                    top, left, bottom, right = settings_frame()
                    self.assertTrue(images, label + "\n" + "\n".join(t.screen.display))
                    for size, (y, x) in images:
                        rows, columns = (size[1] + 15) // 16, (size[0] + 7) // 8
                        self.assertTrue(
                            y + rows <= top or y >= bottom or x + columns <= left or x >= right,
                            (label, size, (y, x, rows, columns), (top, left, bottom, right)),
                        )

                if before_open:
                    before_open(t)
                frames = len(t.stream.frames)
                placements = len(t.stream.placements)
                open_panel(t)
                self.wait(t, title)
                self.wait(t, ready)
                self.settled(
                    t,
                    lambda: bool(history_images(frames, placements, live=True)),
                    seconds=10,
                )
                after = history_images(frames, placements, live=True)
                self.assertTrue(
                    any(size == (48, 48) for size, _ in after),
                    "The history avatar disappeared behind settings\n"
                    + "\n".join(t.screen.display),
                )
                self.assertTrue(
                    any(size == (16, 16) for size, _ in after),
                    "Inline history icons disappeared behind settings\n"
                    + "\n".join(t.screen.display),
                )
                assert_outside_modal(after, "History pixels overlap settings")

                frames = len(t.stream.frames)
                placements = len(t.stream.placements)
                t.resize(*resized)
                self.wait(t, title)
                self.settled(
                    t,
                    lambda: bool(history_images(frames, placements)),
                    seconds=10,
                )
                assert_outside_modal(
                    history_images(frames, placements),
                    "History pixels disappeared after resize",
                )

                t.send("\x1b")
                self.settled(t, lambda: title not in "\n".join(t.screen.display), seconds=8)
                self.assertTrue(
                    any(size == (48, 48) for size, _ in history_images()),
                    "The history avatar did not return after settings closed",
                )
            finally:
                self.assertTrue(t.close())

    def test_visible_video_has_automatic_static_poster_and_reuses_download(self):
        for protocol in protocols("kitty", "sixel", "iterm2"):
            with self.subTest(protocol=protocol), self.serve(self.video, "video/mp4") as server:
                t = self.open(server, protocol=protocol, size=(64, 160))
                try:
                    self.wait_frames(t)
                    self.wait(t, "▶ Fixture")
                    display = "\n".join(t.screen.display)
                    self.assertNotIn("Anexo:", display)
                    self.assertNotIn("Tipo:", display)
                    self.assertNotIn("Reproduzindo", display)
                    if protocol == "kitty":
                        # The 32x24 blue cover carries a white play triangle
                        # in its middle, inside a disc smaller than the cover.
                        def poster():
                            return next(
                                (
                                    pixels
                                    for header, pixels in t.stream.kitty_frames
                                    if (int(header[b"s"]), int(header[b"v"])) == (32, 24)
                                ),
                                None,
                            )

                        wait_for_screen(t, lambda: poster() is not None, "Poster was not drawn")
                        pixels = poster()
                        center = 4 * (12 * 32 + 16)
                        self.assertGreater(
                            min(pixels[center : center + 3]), 230, "Poster has no play mark"
                        )
                        self.assertTrue(
                            pixels[0] < 30 and pixels[2] > 200,
                            "The play mark must leave the cover visible around it",
                        )
                    count = picture_frame_count(t.stream)
                    t.read(0.3)
                    self.assertEqual(
                        picture_frame_count(t.stream), count, "Poster must remain static"
                    )
                    poster_ids = t.stream.live_ids.copy()
                    for key, title in (
                        ("@", "Menções"),
                        ("\x04", "Notificações"),
                        ("\x06", "Buscar mensagens no servidor"),
                        ("\x06\t\t\n", "Filtros da busca"),
                        ("\x02", "Mensagens fixadas"),
                    ):
                        t.send(key)
                        self.wait(t, title)
                        if protocol == "kitty":
                            self.assertTrue(poster_ids <= t.stream.live_ids)
                        self.assertEqual(picture_frame_count(t.stream), count)
                        t.send("\x1b")
                        wait_for_screen(
                            t,
                            lambda: title not in "\n".join(t.screen.display),
                            f"Panel did not close: {title}",
                        )
                        self.assertNotIn(title, "\n".join(t.screen.display))
                        if title == "Filtros da busca":
                            self.wait(t, "Buscar mensagens no servidor")
                            t.send("\x1b")
                            wait_for_screen(
                                t,
                                lambda: (
                                    "Buscar mensagens no servidor"
                                    not in "\n".join(t.screen.display)
                                ),
                                "Search panel did not close",
                            )
                    t.send("\ue00a")
                    self.wait(t, "Mídia 1/1")
                    self.assertNotIn("[Info]", "\n".join(t.screen.display))
                    t.send("\n")
                    self.wait(t, "Reproduzindo")
                    t.send("\x02")
                    self.wait(t, "Propriedades")
                    self.assertNotIn("Mensagens fixadas", "\n".join(t.screen.display))
                    t.send("\x02")
                    wait_for_screen(
                        t,
                        lambda: "Propriedades" not in "\n".join(t.screen.display),
                        "Video properties did not close",
                    )
                    self.assertNotIn("Propriedades", "\n".join(t.screen.display))
                    self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                    t.send("\x1b")
                    self.wait(t, "Foco: Seleção")
                finally:
                    self.assertTrue(t.close())

    def test_video_attachment_reported_as_a_generic_type_keeps_poster_and_player(self):
        # The server detects the type from the file's magic bytes, so a valid
        # video can arrive as a generic binary type.
        with self.serve(self.video, "application/octet-stream", name="movie.mp4") as server:
            t = self.open(server, protocol="kitty", size=(64, 160))
            try:
                self.wait_frames(t)
                self.wait(t, "▶ movie.mp4")
                display = "\n".join(t.screen.display)
                self.assertNotIn("Anexo:", display)
                self.assertNotIn("Tipo:", display)
                count = len(t.stream.frames)
                t.read(0.3)
                self.assertEqual(len(t.stream.frames), count, "Poster must remain static")
                t.send("\ue00a")
                self.wait(t, "Mídia 1/1")
                t.send("\n")
                self.wait(t, "Reproduzindo")
                t.send("\x1b")
                self.wait(t, "Foco: Seleção")
            finally:
                self.assertTrue(t.close())

    def audio_clock(self, terminal):
        # The modal shows "0:05 / 0:30"; the footer mini-player "0:05/0:30".
        match = re.search(r"(\d+):(\d\d) ?/ ?0:30", "\n".join(terminal.screen.display))
        return int(match[1]) * 60 + int(match[2]) if match else None

    def footer(self, terminal):
        return terminal.screen.display[-3]

    def test_audio_plays_in_background_and_ctrl_x_reopens_it(self):
        with self.serve(self.audio, "audio/wave", name="nota.wav") as server:
            t = self.open(server, protocol="kitty")
            try:
                self.wait(t, "[▶] nota.wav")
                t.read(0.5)
                display = "\n".join(t.screen.display)
                # The inline bar shows the size until the audio plays.
                self.assertRegex(display, r"\[▶\] nota\.wav  ─+  469 KB")
                self.assertNotIn("Anexo:", display)
                self.assertNotIn("Tipo:", display)
                # Without a preview, nothing is downloaded before the player opens.
                self.assertFalse(any("/attachments/" in r[1] for r in server.requests))
                t.send("\ue00a")
                self.wait(t, "Mídia 1/1")
                t.send("\n")
                self.wait(t, "Áudio · Esc: segundo plano")
                self.wait(t, "Reproduzindo")
                self.wait(t, "[Repetir: Não]")
                self.assertIn("♪", "\n".join(t.screen.display))
                t.send("]")
                self.wait(t, "1.25×")
                t.send("[[")
                self.wait(t, "0.75×")
                t.send("]")
                self.wait(t, "1×")
                t.send("l")
                self.wait(t, "[Repetir: Sim]")
                t.send("l")
                self.wait(t, "[Repetir: Não]")
                t.send("\x1b")
                wait_for_screen(
                    t,
                    lambda: "Esc: segundo plano" not in "\n".join(t.screen.display),
                    "The audio modal did not close",
                )
                wait_for_screen(t, lambda: "Ctrl+X" in self.footer(t), "Mini-player missing")
                self.assertIn("♪ nota.wav", self.footer(t))
                # The history bar of the playing audio follows its progress.
                wait_for_screen(
                    t,
                    lambda: re.search(
                        r"\[⏸\] nota\.wav  ━*●─*  \d:\d\d / 0:30", "\n".join(t.screen.display)
                    ),
                    "The inline bar does not show the background progress",
                )
                # Its button pauses and resumes without opening the player.
                row = next(i for i, line in enumerate(t.screen.display) if "[⏸] nota.wav" in line)
                t.click(row, t.screen.display[row].index("[⏸]") + 1)
                self.wait(t, "[▶] nota.wav")
                self.assertIn("[▶]", self.footer(t))
                self.assertNotIn("Esc: segundo plano", "\n".join(t.screen.display))
                t.click(row, t.screen.display[row].index("[▶]") + 1)
                self.wait(t, "[⏸] nota.wav")
                before = self.audio_clock(t)
                self.assertIsNotNone(before, self.footer(t))
                wait_for_screen(
                    t,
                    lambda: (self.audio_clock(t) or 0) > before,
                    "Background audio did not keep playing",
                )
                # A conversation switch on the same server keeps it playing.
                t.click(5, 4)
                self.wait(t, "Conteúdo do outro canal")
                self.assertIn("Ctrl+X", self.footer(t))
                position = self.audio_clock(t)
                t.send("\x18")
                self.wait(t, "Áudio · Esc: segundo plano")
                self.wait(t, "Reproduzindo")
                self.assertNotIn("Conteúdo do outro canal", "\n".join(t.screen.display))
                # The running player is reused: the position does not restart.
                self.assertGreaterEqual(self.audio_clock(t), position)
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                t.send("x")
                wait_for_screen(
                    t,
                    lambda: "Esc: segundo plano" not in "\n".join(t.screen.display),
                    "Stop did not close the audio modal",
                )
                # Ctrl+X brought the history back to the audio's message.
                self.wait(t, "Mensagem 0001")
                t.read(0.3)
                self.assertNotIn("Ctrl+X", self.footer(t))
                t.send("\x18")
                self.wait(t, "Nenhum áudio em segundo plano.")
            finally:
                self.assertTrue(t.close())

    def test_leaving_the_server_tab_stops_background_audio(self):
        with self.serve(self.audio, "audio/wave", name="nota.wav") as server:
            t = self.open(server, protocol="kitty")
            try:
                self.wait(t, "[▶] nota.wav")
                t.send("\ue00a\n")
                self.wait(t, "Reproduzindo")
                t.send("\x1b")
                wait_for_screen(t, lambda: "Ctrl+X" in self.footer(t), "Mini-player missing")
                # Panels stay above the inline bar while it repaints each second.
                t.send("\x07")
                self.wait(t, "Ajuda do contexto")
                covered = "\n".join(t.screen.display)
                t.read(2.2)
                self.assertIn("Ajuda do contexto", "\n".join(t.screen.display))
                help_rows = [i for i, line in enumerate(covered.split("\n")) if "Ajuda" in line]
                for i in help_rows:
                    self.assertNotIn("nota.wav", t.screen.display[i])
                t.send("\x1b")
                wait_for_screen(
                    t,
                    lambda: "Ajuda do contexto" not in "\n".join(t.screen.display),
                    "Help did not close",
                )
                self.wait(t, "[⏸] nota.wav")
                t.send("\x14")
                self.wait(t, "[Renovar]")
                t.send("\x14")
                self.wait(t, "[▶] nota.wav")
                t.read(0.3)
                self.assertNotIn("Ctrl+X", self.footer(t))
            finally:
                self.assertTrue(t.close())

    def test_audio_reported_as_a_generic_type_restarts_after_the_end(self):
        with self.serve(self.short_audio, "application/octet-stream", name="voz.wav") as server:
            t = self.open(server, protocol="kitty")
            try:
                self.wait(t, "[▶] voz.wav")
                t.send("\ue00a\n")
                self.wait(t, "Áudio · Esc: segundo plano")
                self.wait(t, "Fim · ")
                t.send(" ")
                self.wait(t, "Reproduzindo")
                self.wait(t, "Fim · ")
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())

    def test_audio_player_works_with_chafa_characters(self):
        # Without a graphics protocol the card, options and mini-player are text.
        with self.serve(self.cover_audio, "audio/flac", name="faixa.flac") as server:
            t = self.open(server, sixel=False)
            try:
                self.wait(t, "[▶] faixa.flac")
                t.send("\ue00a\n")
                self.wait(t, "Reproduzindo")
                self.wait(t, "[Repetir: Não]")
                t.send("\x1b")
                wait_for_screen(t, lambda: "Ctrl+X" in self.footer(t), "Mini-player missing")
                self.assertEqual(t.stream.frames, [])
                t.send("\x18")
                self.wait(t, "Reproduzindo")
                t.send("x")
                wait_for_screen(
                    t,
                    lambda: "Ctrl+X" not in self.footer(t),
                    "Stop did not remove the mini-player",
                )
            finally:
                self.assertTrue(t.close())

    def test_audio_cover_is_shown_and_released_in_background(self):
        for protocol in protocols("kitty", "sixel"):
            with (
                self.subTest(protocol=protocol),
                self.serve(self.cover_audio, "audio/flac", name="faixa.flac") as server,
            ):
                t = self.open(server, protocol=protocol)
                try:
                    self.wait(t, "[▶] faixa.flac")
                    frames = len(t.stream.frames)
                    t.send("\ue00a\n")
                    self.wait(t, "Reproduzindo")
                    self.wait_frames(t, frames + 1)
                    # The cover is a still picture: the audio keeps playing under it.
                    self.wait(t, " / 0:10")
                    self.assertNotIn("Fim · ", "\n".join(t.screen.display))
                    if protocol == "kitty":
                        header, pixels = t.stream.kitty_frames[-1]
                        center = (
                            int(header[b"v"]) // 2 * int(header[b"s"]) + int(header[b"s"]) // 2
                        ) * 4
                        self.assertGreater(pixels[center], 200)
                        self.assertLess(pixels[center + 2], 40)
                        player = int(header[b"i"])
                    t.send("\x1b")
                    wait_for_screen(t, lambda: "Ctrl+X" in self.footer(t), "Mini-player missing")
                    if protocol == "kitty":
                        wait_for_screen(
                            t,
                            lambda: player not in t.stream.live_ids,
                            "The cover stayed on screen after the modal closed",
                        )
                finally:
                    self.assertTrue(t.close())

    def test_video_plays_while_the_attachment_still_downloads(self):
        # The loopback bridge must expose the growing attachment before the
        # transfer ends, with the authenticated request staying in the client.
        release = threading.Event()
        body = ChunkedBody(self.video, pieces=12, delay=0.3, hold=release, content_length=True)
        with self.serve(self.video, "video/mp4", chunked=body) as server:
            # Match the Kitty responder's fixed palette. The PTY observer does
            # not apply OSC 4 palette redefinitions from generic xterm mode.
            t = self.open(
                server,
                protocol="kitty",
                size=(64, 160),
                environment={"KITTY_WINDOW_ID": "papo-test"},
            )
            try:
                self.wait(t, "▶ Fixture")
                self.wait(t, "Carregando prévia do vídeo…")
                t.send("\ue00a")
                self.wait(t, "Mídia 1/1")
                t.send("\n")
                self.wait(t, "Carregando mídia")
                self.assertIsNone(body.started, "Fixture responded before the client opened it")
                release.set()
                self.wait(t, "Reproduzindo")
                self.assertIsNone(
                    body.finished,
                    "Player showed its first frame only after the whole download",
                )
                t.send(" ")
                self.wait(t, "Pausado")
                wait_for_screen(
                    t,
                    lambda: (
                        len(self.video) // 4 <= body.sent < len(self.video)
                        and body.finished is None
                        and self.timeline_cells(t) is not None
                    ),
                    "Attachment did not expose a partial download",
                )
                self.assertNotIn("Baixando", "\n".join(t.screen.display))
                cells = self.timeline_cells(t)
                orange = white = gray = 0
                for cell in cells:
                    red, green, blue = self.cell_rgb(cell)
                    if cell.data == "●":
                        self.assertTrue(self.is_orange(cell), "playhead lost its orange color")
                        orange += 1
                    elif cell.data == "━":
                        if self.is_orange(cell):
                            orange += 1
                        else:
                            self.assertGreaterEqual(
                                min(red, green, blue),
                                240,
                                "downloaded timeline is not white",
                            )
                            white += 1
                    elif cell.data == "─":
                        self.assertLessEqual(
                            max(red, green, blue), 200, "pending timeline is not gray"
                        )
                        gray += 1
                    else:
                        self.fail(f"Unexpected timeline cell {cell.data!r}")
                self.assertGreater(orange, 0, "\n".join(t.screen.display))
                self.assertGreater(white, 0, "\n".join(t.screen.display))
                self.assertGreater(gray, 0, "\n".join(t.screen.display))
                wait_for_screen(
                    t,
                    lambda: body.finished is not None,
                    "Attachment download did not finish while the player was open",
                )

                def timeline_has_no_pending():
                    cells = self.timeline_cells(t)
                    return cells is not None and all(cell.data != "─" for cell in cells)

                wait_for_screen(
                    t,
                    timeline_has_no_pending,
                    "Downloaded timeline kept gray cells",
                )
                self.assertGreater(len(t.stream.frames), 1)
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                t.send("\x1b")
                self.wait(t, "Foco: Seleção")
            finally:
                self.assertTrue(t.close())

    def test_embed_video_plays_while_the_relay_still_downloads(self):
        # Embed videos use the /embeds/{id}/video relay while the client keeps
        # the cookie and rate budget; the local bridge only republishes bytes.
        release = threading.Event()
        body = ChunkedBody(self.video, pieces=12, delay=0.3, hold=release)
        with self.serve(self.video, "video/mp4", chunked=body) as server:
            server.messages[0]["attachments"] = []
            server.messages[0]["embeds"] = [
                {
                    "id": uuid(902),
                    "source_type": "link",
                    "url": "https://example.invalid/video",
                    "video": {"mime_type": "video/mp4"},
                }
            ]
            t = self.open(server, protocol="kitty", size=(64, 160))
            try:
                self.wait(t, "▶ Abrir player")
                t.send("\ue00a")
                self.wait(t, "Mídia 1/1")
                t.send("\n")
                self.wait(t, "Carregando mídia")
                self.assertIsNone(body.started)
                release.set()
                self.wait(t, "Reproduzindo")
                self.assertIsNone(body.finished, "Embed video waited for the whole relay")
                wait_for_screen(
                    t,
                    lambda: body.finished is not None,
                    "Embed video relay did not finish while the player was open",
                )
                self.assertGreater(len(t.stream.frames), 1)
                self.assertEqual(sum("/embeds/" in r[1] for r in server.requests), 1)
                t.send("\x1b")
                self.wait(t, "Foco: Seleção")
            finally:
                self.assertTrue(t.close())

    def test_player_volume_is_kept_after_closing_and_between_sessions(self):
        with self.serve(self.video, "video/mp4") as server:
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                t.send("\ue00a")
                self.wait(t, "Mídia 1/1")
                t.send("\n")
                self.wait(t, "Reproduzindo")
                t.send("\x1bOA" * 3)
                self.wait(t, " 65%")
                t.send("\x1b")
                self.wait(t, "Foco: Seleção")
                path = Path(t.configuration.name, "papo-tui", "config.json")
                deadline = time.monotonic() + 5
                while time.monotonic() < deadline and not path.exists():
                    t.read(0.05)
                    time.sleep(0.05)
                self.assertTrue(path.exists(), "The player volume was not saved")
                self.assertEqual(json.loads(path.read_text())["player_volume"], 65)
                # A new session starts with the level kept in the profile.
                second = self.open(
                    server, protocol="kitty", environment={"XDG_CONFIG_HOME": t.configuration.name}
                )
                try:
                    self.wait_frames(second)
                    second.send("\ue00a")
                    self.wait(second, "Mídia 1/1")
                    second.send("\n")
                    self.wait(second, " 65%")
                    second.send("\x1bOA")
                    self.wait(second, " 70%")
                finally:
                    self.assertTrue(second.close())
            finally:
                self.assertTrue(t.close())

    def test_kitty_video_pause_seek_resize_and_cleanup(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            self.serve(self.video, "video/mp4") as server,
        ):
            t = self.open(server, protocol="kitty", environment={"TMPDIR": directory})
            try:
                self.wait_frames(t)
                t.send("Rascunho Kitty\x1b\ue00a\n")
                self.wait_frames(t, 2)
                self.wait(t, "Reproduzindo")
                self.assertEqual(set(t.stream.protocols), {"kitty"})
                first_player_frame = len(t.stream.kitty_frames) - 1
                header, pixels = t.stream.kitty_frames[-1]
                player_id = int(header[b"i"])
                self.assertEqual(len(pixels), int(header[b"s"]) * int(header[b"v"]) * 4)
                center = (int(header[b"v"]) // 2 * int(header[b"s"]) + int(header[b"s"]) // 2) * 4
                self.assertGreater(pixels[center + 2], 230)
                self.assertLess(pixels[center], 25)
                t.send(" ")
                self.wait(t, "Pausado")
                t.send("\x1bOC\x1bOA")
                t.send("m")
                self.assertEqual(
                    {int(header[b"i"]) for header, _ in t.stream.kitty_frames[first_player_frame:]},
                    {player_id},
                )
                self.assertNotIn(player_id, t.stream.deleted_ids)
                t.send("\x07")
                self.wait(t, "Ajuda do contexto")
                self.wait(t, "Player de vídeo")
                self.wait(t, "Pausar ou continuar")
                # Help absorbs playback commands and restores the paused player.
                t.send(" m\x1f")
                self.wait(t, "Ajuda global")
                t.send("\x1b")
                self.wait(t, "Pausado")
                self.assertIn(player_id, t.stream.live_ids)
                self.assertGreater(t.stream.synchronizations, 0)
                frames = len(t.stream.frames)
                t.resize(28, 100)
                self.wait_frames(t, frames + 1)
                self.wait(t, "Pausado")
                # The player is the scaled placement; history media and editor
                # icons may also be sent, but only around the modal.
                player_id = next(
                    int(v[b"i"]) for v in reversed(t.stream.placements) if v.get(b"c", b"0") != b"0"
                )
                display = t.screen.display
                top = next(i for i, line in enumerate(display) if "Mídia · Esc" in line)
                left = display[top].index("l")
                right = display[top].rindex("k") + 1
                bottom = (
                    next(y for y in range(top + 1, t.screen.lines) if display[y][left] == "m") + 1
                )
                sizes = {
                    int(h[b"i"]): (int(h[b"s"]), int(h[b"v"])) for h, _ in t.stream.kitty_frames
                }
                latest = {
                    (int(v[b"i"]), int(v[b"p"])): (v, position)
                    for v, position in zip(t.stream.placements, t.stream.placement_positions)
                }
                for pair in {pair for pair in t.stream.live_placements if pair[0] != player_id}:
                    values, (y, x) = latest[pair]
                    width = int(values.get(b"w", sizes.get(pair[0], (0, 0))[0]))
                    height = int(values.get(b"h", sizes.get(pair[0], (0, 0))[1]))
                    rows, columns = (height + 15) // 16, (width + 7) // 8
                    self.assertTrue(
                        y + rows <= top or y >= bottom or x + columns <= left or x >= right,
                        (pair, (y, x, rows, columns), (top, left, bottom, right)),
                    )
                t.send("\x1b")
                self.wait(t, "Rascunho Kitty")
                self.assertNotIn(player_id, t.stream.live_ids)
                self.assertLessEqual(len(t.stream.live_ids), 1)  # Static inline poster remains.
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())
            self.assertEqual(list(Path(directory).iterdir()), [])

    def test_stationary_images_are_retained_across_focus_and_typing(self):
        for protocol in protocols("sixel", "kitty", "iterm2"):
            with (
                self.subTest(protocol=protocol),
                self.serve(self.images["png"], "image/png") as server,
            ):
                t = self.open(server, protocol=protocol)
                try:
                    self.wait_frames(t)
                    t.read(0.2)
                    frames = picture_frame_count(t.stream)
                    deletes = len(t.stream.deleted_ids)
                    placements = len(t.stream.placements)
                    for key in ("draft", "\x1b", "\n", "\x1b", "\x1b", "\n"):
                        t.send(key)
                        t.read(0.08)
                        self.assertEqual(
                            picture_frame_count(t.stream),
                            frames,
                            "Stationary picture was retransmitted",
                        )
                        self.assertEqual(
                            len(t.stream.deleted_ids), deletes, "Stationary picture was deleted"
                        )
                        self.assertEqual(
                            len(t.stream.placements), placements, "Stationary picture was replaced"
                        )
                    self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                finally:
                    self.assertTrue(t.close())

    def test_moderation_update_changes_the_open_viewer_properties(self):
        from realtime_mock import RealtimeMock
        from history_mock import CHANNEL

        with RealtimeMock(count=1) as server:
            server.messages[0]["attachments"] = [
                {
                    "id": uuid(901),
                    "mime_type": "image/png",
                    "original_file_name": "Fixture",
                    "size_bytes": len(self.images["png"]),
                    "moderation_status": "clean",
                }
            ]
            original = server.route

            def route(method, path, body):
                if "/attachments/" in path:
                    return 200, self.images["png"], None, None, "image/png"
                return original(method, path, body)

            server.api_handler = route
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                t.send("\ue00a\n")
                self.wait(t, "[Info]")
                t.send("i")
                self.wait(t, "Propriedades")
                self.wait(t, "clean")
                self.wait(t, "Tempo real conectado")
                requests = sum("/messages" in r[1] for r in server.requests)
                server.emit(
                    {
                        "type": "attachment_moderation_update",
                        "channel_id": CHANNEL,
                        "message_id": server.messages[0]["id"],
                        "attachment_id": uuid(901),
                        "status": "sensitive",
                    }
                )
                self.wait(t, "sensitive")
                self.assertNotIn("clean", "\n".join(t.screen.display))
                self.assertEqual(sum("/messages" in r[1] for r in server.requests), requests)
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())

    def test_identical_embed_update_invalidates_pixels_in_history_and_account(self):
        from realtime_mock import RealtimeMock
        from history_mock import CHANNEL

        with RealtimeMock(count=1) as server:
            embed = {
                "id": uuid(902),
                "source_type": "custom",
                "title": "Mutable preview",
                "thumbnail": {"mime_type": "image/png"},
                "fields": [],
            }
            server.messages[0]["embeds"] = [embed]
            original = server.route
            content = self.images["png"]
            calls = 0

            def route(method, path, body):
                nonlocal calls
                if "/embeds/" in path:
                    calls += 1
                    return 200, {
                        "id": uuid(902),
                        "image_data": base64.b64encode(content).decode(),
                        "author_image_data": None,
                    }
                return original(method, path, body)

            server.api_handler = route
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                t.resize(40, 100)
                t.read(0.15)
                self.assertEqual(calls, 1)
                old_ids = {header[b"i"] for header, _ in t.stream.kitty_frames}
                content = self.images["webp"]
                event = {
                    "type": "message_embeds_update",
                    "channel_id": CHANNEL,
                    "message_id": server.messages[0]["id"],
                    "embeds": [embed],
                }
                server.emit(event)
                deadline = time.monotonic() + 5
                while (
                    calls < 2
                    or not ({header[b"i"] for header, _ in t.stream.kitty_frames} - old_ids)
                ) and time.monotonic() < deadline:
                    t.read(0.03)
                self.assertEqual(calls, 2)
                self.assertTrue({header[b"i"] for header, _ in t.stream.kitty_frames} - old_ids)
                self.assertEqual(sum("/messages" in r[1] for r in server.requests), 1)
                t.send("Preserved draft")
                t.send("\x14")
                self.wait(t, "[Canais]")
                content = self.images["png"]
                server.emit(event)
                t.read(0.2)
                t.send("\x14")
                self.wait(t, "geral")
                t.send("\x1bOB\n")
                self.wait(t, "Preserved draft")
                deadline = time.monotonic() + 5
                while calls < 3 and time.monotonic() < deadline:
                    t.read(0.03)
                self.assertEqual(calls, 3)
            finally:
                self.assertTrue(t.close())

    def test_identical_images_have_one_kitty_image_and_four_positions(self):
        for shared_id in (False, True):
            with (
                self.subTest(shared_resource=shared_id),
                self.serve(self.images["png"], "image/png") as server,
            ):
                original = server.messages[0]["attachments"][0]
                server.messages[0]["attachments"] = [
                    dict(original, id=uuid(901 if shared_id else 901 + i)) for i in range(4)
                ]
                t = self.open(server, protocol="kitty")
                try:
                    t.resize(64, 80)
                    deadline = time.monotonic() + 10
                    while len(t.stream.live_placements) < 4 and time.monotonic() < deadline:
                        t.read(0.03)
                    self.assertEqual(len(t.stream.live_placements), 4)
                    self.assertEqual(len(t.stream.live_ids), 1)
                    self.assertEqual(len({p[b"p"] for p in t.stream.placements}), 4)
                    self.assertEqual(
                        sum("/attachments/" in r[1] for r in server.requests), 1 if shared_id else 4
                    )
                    self.assertEqual(len({header[b"i"] for header, _ in t.stream.kitty_frames}), 1)
                    t.send("Shared pixels")
                    self.assertEqual(len(t.stream.live_placements), 4)
                    t.click(5, 4)
                    self.wait(t, "Conteúdo do outro canal")
                    t.read(0.1)
                    self.assertFalse(t.stream.live_ids)
                finally:
                    self.assertTrue(t.close())

    def test_image_gallery_wraps_with_gaps_and_keeps_click_targets(self):
        for embed in (False, True):
            with (
                self.subTest(embed=embed),
                self.serve(self.images["png"], "image/png", embed=embed) as server,
            ):
                if embed:
                    server.messages[0]["embeds"] = [
                        {
                            "id": uuid(901 + i),
                            "source_type": "link",
                            "title": "Preview " + str(i + 1),
                            "thumbnail": {"mime_type": "image/png"},
                        }
                        for i in range(4)
                    ]
                    parent = server.api_handler

                    def route(method, path, body):
                        if "/embeds/" in path:
                            return 200, {
                                "id": path.rsplit("/", 1)[1],
                                "image_data": base64.b64encode(self.images["png"]).decode(),
                                "author_image_data": None,
                            }
                        return parent(method, path, body)

                    server.api_handler = route
                else:
                    original = server.messages[0]["attachments"][0]
                    server.messages[0]["attachments"] = [
                        dict(original, id=uuid(901 + i)) for i in range(4)
                    ]
                t = self.open(server, protocol="kitty")
                try:
                    # One-pixel cells still reserve 48 columns for the avatar.
                    t.resize(50, 180)
                    t.send("\x1b[6;4;1t")

                    def slots():
                        live = {}
                        for position, p in zip(t.stream.placement_positions, t.stream.placements):
                            key = int(p[b"i"]), int(p[b"p"])
                            if key in t.stream.live_placements:
                                live[key] = (*position, int(p[b"w"]), int(p[b"h"]))
                        return sorted(live.values())

                    def wait_rows(rows):
                        deadline = time.monotonic() + 10
                        while time.monotonic() < deadline:
                            found = slots()
                            if (
                                len(found) == 4
                                and len({p[0] for p in found}) == rows
                                and all(p[2:] == (16, 12) for p in found)
                            ):
                                return found
                            t.read(0.03)
                        self.fail("Gallery placements did not settle: " + repr(slots()))

                    wide = wait_rows(1)
                    gap = 6 if embed else 2  # Cards retain two padding columns on either side.
                    self.assertTrue(all(wide[i + 1][1] - wide[i][1] == 16 + gap for i in range(3)))
                    t.resize(50, 124)
                    narrow = wait_rows(2)
                    self.assertEqual(narrow[0][0], narrow[1][0])
                    self.assertEqual(narrow[2][0], narrow[3][0])
                    self.assertEqual(narrow[0][1], narrow[2][1])
                    self.assertEqual(narrow[2][0] - narrow[0][0], 8 if embed else 4)
                    self.assertEqual(len(t.stream.live_ids), 1)
                    endpoint = "/embeds/" if embed else "/attachments/"
                    self.assertEqual(sum(endpoint in r[1] for r in server.requests), 4)
                    t.click(narrow[0][0] + 1, narrow[0][1] + 16)
                    self.assertNotIn("[Info]", "\n".join(t.screen.display))
                    t.click(narrow[1][0] + 1, narrow[1][1] + 8)
                    self.wait(t, "[Info]")
                    t.send("i")
                    self.wait(t, "Propriedades")
                    self.wait(t, uuid(902)[-6:])
                    t.send("\x1b")
                    self.wait(t, "Conversar em #")
                    self.assertEqual(sum(endpoint in r[1] for r in server.requests), 4)
                finally:
                    self.assertTrue(t.close())

    def test_kitty_scrolling_repositions_and_crops_without_retransmission(self):
        with self.serve(self.tall_image, "image/png") as server:
            server.messages[0]["content"] = "\n".join("Line %d" % n for n in range(30))
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                t.read(0.2)
                t.send("\x1b[5~")
                # PageUp moves a whole history viewport; four rows back leave
                # the top of the image cropped at the bottom edge. The terminal
                # kept its pixels, so it is only placed again.
                for _ in range(4):
                    t.send("\x1bOB")
                    t.read(0.08)
                wait_for_screen(
                    t,
                    lambda: (
                        t.stream.live_ids and any(int(p[b"h"]) < 96 for p in t.stream.placements)
                    ),
                    "The picture was not placed cropped",
                )
                t.read(0.15)
                frames = len(t.stream.frames)
                self.assertEqual(frames, 1)
                image_id = t.stream.placements[-1][b"i"]
                deletes = len(t.stream.deleted_ids)
                initial = len(t.stream.placements)
                for _ in range(2):
                    t.send("\x1bOB")
                    t.read(0.08)
                self.assertGreater(len(t.stream.placements), initial)
                self.assertEqual(len(t.stream.frames), frames)
                self.assertEqual(len(t.stream.deleted_ids), deletes)
                self.assertEqual({p[b"i"] for p in t.stream.placements[initial:]}, {image_id})
                self.assertEqual(len({p[b"p"] for p in t.stream.placements}), 1)
                self.assertTrue(any(int(p[b"h"]) < 96 for p in t.stream.placements))
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())

    def test_kitty_image_scrolled_away_and_back_keeps_its_pixels_in_the_terminal(self):
        # A trackpad gesture crosses pictures again and again: one that leaves the view loses
        # only its placement, and coming back places it without sending its pixels again.
        with self.serve(self.tall_image, "image/png") as server:
            server.messages[0]["content"] = "\n".join("Line %d" % n for n in range(60))
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                t.read(0.2)
                frames = len(t.stream.frames)
                image_id = t.stream.placements[-1][b"i"]
                for _ in range(3):
                    t.send("\x1b[5~")
                wait_for_screen(
                    t, lambda: not t.stream.live_ids, "The picture stayed placed out of view"
                )
                self.assertIn(int(image_id), t.stream.deleted_ids)
                placements = len(t.stream.placements)
                for _ in range(3):
                    t.send("\x1b[6~")
                wait_for_screen(
                    t,
                    lambda: len(t.stream.placements) > placements,
                    "The picture was not placed again",
                )
                self.assertEqual(t.stream.placements[-1][b"i"], image_id)
                self.assertEqual(len(t.stream.frames), frames)
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())

    def test_resize_repaints_images_that_already_fit_at_original_size(self):
        for protocol in protocols("sixel", "kitty", "iterm2"):
            with (
                self.subTest(protocol=protocol),
                self.serve(self.images["png"], "image/png") as server,
            ):
                t = self.open(server, protocol=protocol)
                try:
                    self.wait_frames(t)
                    t.resize(35, 120)
                    self.wait_frames(t, 2)
                    t.read(0.2)
                    frame = t.stream.frames[-1]
                    frames = len(t.stream.frames)
                    t.resize(35, 140)
                    self.wait_frames(t, frames + 1)
                    self.assertEqual(t.stream.frames[-1], frame)
                    self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                finally:
                    self.assertTrue(t.close())

    def test_cached_crops_scroll_without_a_loading_placeholder(self):
        for protocol in protocols("sixel", "iterm2"):
            with (
                self.subTest(protocol=protocol),
                self.serve(self.tall_image, "image/png") as server,
            ):
                server.messages[0]["content"] = "\n".join("Line %d" % n for n in range(30))
                t = self.open(server, protocol=protocol)
                try:
                    self.wait_frames(t)
                    t.send("\x1b[5~")
                    for _ in range(5):
                        t.send("\x1bOB")
                        t.read(0.08)
                        self.assertNotIn("Carregando imagem", "\n".join(t.screen.display))
                    self.assertGreater(len(t.stream.frames), 2)
                    self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                finally:
                    self.assertTrue(t.close())

    def test_modal_fits_small_embed_and_properties_reuses_download(self):
        with self.serve(self.images["png"], "image/png", embed=True) as server:
            server.messages[0]["embeds"] = [
                {
                    "id": uuid(902),
                    "source_type": "link",
                    "created_at": "2026-10-14T15:51:18Z",
                    "title": "Link preview",
                    "thumbnail": {"mime_type": "image/png", "size_bytes": len(self.images["png"])},
                    "image": {"mime_type": "image/png"},
                }
            ]
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                t.send("\ue00a\n")
                self.wait(t, "[Info]")
                self.wait(t, "Imagem")
                self.wait_raster(t, lambda w, h: w >= 232 and h >= 176)
                t.read(0.1)
                # 80x24: viewer keeps channels at x<26, with outer margins
                # at (30,3). The image area spans x=33..72 and y=6..16.
                self.assertEqual(t.stream.placement_positions[-1], (6, 38))
                placement = t.stream.placements[-1]
                self.assertEqual((int(placement[b"w"]), int(placement[b"h"])), (234, 176))
                self.assertIn("Canais", "\n".join(t.screen.display))
                frames = len(t.stream.frames)
                image_id = t.stream.placements[-1][b"i"]
                t.send("\x07")
                self.wait(t, "Ajuda do contexto")
                self.wait(t, "Visualizador de mídia")
                self.wait(t, "Trocar a imagem")
                self.assertNotIn("Pausar ou continuar", "\n".join(t.screen.display))
                placed = len(t.stream.placements)
                t.send("\x1b")
                self.wait(t, "[Info]")
                # The terminal kept the image's pixels: it is only placed again.
                wait_for_screen(
                    t,
                    lambda: (
                        len(t.stream.placements) > placed
                        and t.stream.placements[-1][b"i"] == image_id
                    ),
                    "The image was not placed again",
                )
                self.assertEqual(len(t.stream.frames), frames)
                t.click(4, 33)
                self.wait(t, "Propriedades")
                t.read(0.15)
                self.wait_frames(t, frames + 1)
                t.read(0.1)
                self.assertEqual(t.stream.placement_positions[-1], (7, 33))
                placement = t.stream.placements[-1]
                self.assertEqual((int(placement[b"w"]), int(placement[b"h"])), (168, 126))
                self.assertIn("image/png", "\n".join(t.screen.display))
                self.assertIn(str(len(self.images["png"])) + " bytes", "\n".join(t.screen.display))
                frames = len(t.stream.frames)
                placed = len(t.stream.placements)
                t.click(4, 33)
                t.read(0.1)
                wait_for_screen(
                    t,
                    lambda: (
                        "Propriedades" not in "\n".join(t.screen.display)
                        and len(t.stream.placements) > placed
                        and t.stream.placements[-1][b"i"] == image_id
                    ),
                    "Image properties did not close",
                )
                self.assertNotIn("Propriedades", "\n".join(t.screen.display))
                self.assertEqual(t.stream.placement_positions[-1], (6, 38))
                # The terminal kept the larger variant's pixels while the
                # properties showed the smaller one: it is only placed again.
                self.assertEqual(len(t.stream.frames), frames)
                t.click(8, 4)
                wait_for_screen(
                    t,
                    lambda: "Esc: voltar" not in "\n".join(t.screen.display),
                    "Image viewer did not close",
                )
                self.assertNotIn("Esc: voltar", "\n".join(t.screen.display))
                self.assertIn("# geral", "\n".join(t.screen.display))
                self.assertEqual(sum("/embeds/" in r[1] for r in server.requests), 1)
                self.assertFalse(
                    any("/channels/" + uuid(11) + "/messages" in r[1] for r in server.requests)
                )
            finally:
                self.assertTrue(t.close())

    def test_kitty_rejected_probe_keeps_chafa_fallback(self):
        with self.serve(self.images["png"], "image/png") as server:
            t = self.open(server, sixel=False)
            try:
                query = re.search(rb"\x1b_Gi=(\d+),s=1,v=1,a=q", t.output)
                self.assertIsNotNone(query)
                t.send("\x1b_Gi=" + query[1].decode() + ";ENOTSUP\x1b\\\x1b[6;16;8t")
                deadline = time.monotonic() + 5
                while (
                    not any("/attachments/" in r[1] for r in server.requests)
                    and time.monotonic() < deadline
                ):
                    t.read(0.03)
                self.assertTrue(any("/attachments/" in r[1] for r in server.requests))
                self.assertNotIn("ENOTSUP", "\n".join(t.screen.display))
                self.assertFalse(t.stream.frames)
            finally:
                self.assertTrue(t.close())

    def test_kitty_delayed_fragmented_reply_enables_existing_viewport(self):
        with self.serve(self.images["png"], "image/png") as server:
            t = self.open(server, sixel=False)
            try:
                self.wait(t, "Conversar em #")
                query = re.search(rb"\x1b_Gi=(\d+),s=1,v=1,a=q", t.output)
                self.assertIsNotNone(query)
                t.send("\x1b_Gi=" + query[1].decode())
                t.send(";OK\x1b\\")
                t.send("\x1b[6;16;8t")
                self.wait_frames(t)
                self.assertEqual(set(t.stream.protocols), {"kitty"})
                self.assertNotIn("OK", "\n".join(t.screen.display))
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())

    def test_iterm2_inline_pixels_and_video_controls(self):
        with self.serve(self.images["png"], "image/png") as server:
            t = self.open(server, protocol="iterm2")
            try:
                self.wait_frames(t)
                self.assertEqual(set(t.stream.protocols), {"iterm2"})
                payload = base64.b64decode(
                    t.stream.frames[-1].split(b":", 1)[1][:-1], validate=True
                )
                self.assertEqual(payload[:4], b"II*\0")
                first_ifd = int.from_bytes(payload[4:8], "little")
                count = int.from_bytes(payload[first_ifd : first_ifd + 2], "little")
                tags = {}
                for offset in range(first_ifd + 2, first_ifd + 2 + count * 12, 12):
                    tags[int.from_bytes(payload[offset : offset + 2], "little")] = int.from_bytes(
                        payload[offset + 8 : offset + 12], "little"
                    )
                self.assertLessEqual(tags[256], 640)
                self.assertLessEqual(tags[257], 360)
                self.assertGreater(payload[tags[273]], 230)
                t.send("\ue00a\n")
                self.wait_frames(t, 2)
                t.send("\x1b")
                self.wait(t, "Conversar em #")
            finally:
                self.assertTrue(t.close())
        with self.serve(self.video, "video/mp4") as server:
            t = self.open(server, protocol="iterm2")
            try:
                self.wait(t, "Mensagem 0001")
                t.send("\ue00a\n")
                self.wait_frames(t, 2)
                self.wait(t, "Reproduzindo")
                t.send(" ")
                self.wait(t, "Pausado")
                t.resize(28, 100)
                self.wait(t, "Pausado")
                self.assertEqual(set(t.stream.protocols), {"iterm2"})
                t.send("\x1b")
                self.wait(t, "Conversar em #")
            finally:
                self.assertTrue(t.close())

    def test_channel_navigation_preserves_image_and_reopening_uses_cache(self):
        with self.serve(self.images["png"], "image/png") as server:
            t = self.open(server)
            try:
                self.wait_frames(t)
                t.send("Rascunho com imagem\x1b")
                t.click(4, 4)
                t.read(0.2)
                conversation = [row[26:] for row in t.screen.display[5:-3]]
                pictures = picture_frame_count(t.stream)
                requests = [
                    r for r in server.requests if "/messages" in r[1] or "/attachments/" in r[1]
                ]
                for key in ("\x1bOB", "\x1bOA", "\x1bOH", "\x1bOF", "\x1b[5~", "\x1b[6~"):
                    t.send(key)
                    self.assertEqual([row[26:] for row in t.screen.display[5:-3]], conversation)
                    self.assertEqual(
                        picture_frame_count(t.stream), pictures, "Navigation redrew the image"
                    )
                frames = len(t.stream.frames)
                t.send("\x1bOH\x1bOB\n")
                self.wait(t, "Rascunho com imagem")
                t.send("\ue00a\n")
                self.wait(t, "Imagem")
                self.wait_frames(t, frames + 1)
                self.assertEqual(
                    [r for r in server.requests if "/messages" in r[1] or "/attachments/" in r[1]],
                    requests,
                )
                t.send("\x1b")
                self.wait(t, "Rascunho com imagem")
            finally:
                self.assertTrue(t.close())

    def test_embed_author_and_thumbnail_share_header(self):
        with self.serve(self.images["png"], "image/png", embed=True) as server:
            parent = server.api_handler

            def route(method, path, body):
                if "/embeds/" in path:
                    encoded = base64.b64encode(self.images["png"]).decode()
                    return 200, {
                        "id": uuid(902),
                        "image_data": encoded,
                        "author_image_data": encoded,
                    }
                return parent(method, path, body)

            server.api_handler = route
            server.messages[0]["content"] = None
            server.messages[0]["embeds"] = [
                {
                    "id": uuid(902),
                    "source_type": "custom",
                    "author": {"name": "Info", "media": {"mime_type": "image/png"}},
                    "site_name": "Info",
                    "title": "Example Title",
                    "url": "https://example.com",
                    "thumbnail": {"mime_type": "image/png"},
                    "footer": {"text": "Example Footer"},
                }
            ]
            t = self.open(server, protocol="kitty")
            try:
                t.resize(35, 120)
                t.send("\x1bOH")
                self.wait(t, "Info")
                self.wait_frames(t, 2)
                t.read(0.15)
                sizes = {
                    (int(header[b"c"]), int(header[b"r"])) for header, _ in t.stream.kitty_frames
                }
                self.assertIn((4, 2), sizes)
                self.assertIn((12, 4), sizes)
                self.assertEqual(sum("/embeds/" in r[1] for r in server.requests), 1)
                display = "\n".join(t.screen.display)
                self.assertEqual(display.count("Info"), 1)
                self.assertNotIn("Avatar do autor", display)
                self.assertNotIn("[Imagem]", display)
                self.assertNotIn("https://example.com", display)
                self.assertNotIn("Sem conteúdo textual", display)
                self.assertNotIn("Rodapé:", display)
            finally:
                self.assertTrue(t.close())

    def test_embed_thumbnail_base64_and_unavailable_extra_image(self):
        with self.serve(self.images["png"], "image/png", embed=True) as server:
            server.messages[0]["embeds"] = [
                {
                    "id": uuid(902),
                    "title": "Embed fixture",
                    "thumbnail": {"mime_type": "image/png"},
                    "image": {"mime_type": "image/png"},
                    "footer": {"text": "Footer"},
                }
            ]
            t = self.open(server)
            try:
                # Keep the thumbnail and fallback notice visible together;
                # message indentation reduces the card's available width.
                t.resize(30, 100)
                self.wait_frames(t)
                self.wait(t, "indisponível no backend")
                self.assertEqual(sum("/embeds/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())

    def test_embed_with_only_an_image_shows_it_from_image_data(self):
        # Without a thumbnail, image_data is the embed's image.
        with self.serve(self.images["png"], "image/png", embed=True) as server:
            server.messages[0]["embeds"] = [
                {
                    "id": uuid(902),
                    "source_type": "custom",
                    "title": "Embed fixture",
                    "image": {"mime_type": "image/png", "size_bytes": len(self.images["png"])},
                }
            ]
            t = self.open(server, protocol="kitty")
            try:
                self.wait_frames(t)
                self.assertNotIn("indisponível no backend", "\n".join(t.screen.display))
                self.assertEqual(sum("/embeds/" in r[1] for r in server.requests), 1)
                t.send("\n")
                self.wait(t, "[Info]")
                self.wait(t, "Imagem do embed")
                self.assertEqual(sum("/embeds/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())

    def test_corrupt_image_and_cancelled_video_leave_no_files(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            self.serve(b"not an image", "image/png") as server,
        ):
            t = self.open(server, environment={"TMPDIR": directory})
            try:
                self.wait(t, "Imagem inválida")
            finally:
                self.assertTrue(t.close())
            self.assertEqual(list(Path(directory).iterdir()), [])
        with (
            tempfile.TemporaryDirectory() as directory,
            self.serve(self.video, "video/mp4", slow=True) as server,
        ):
            t = self.open(server, environment={"TMPDIR": directory})
            try:
                self.wait(t, "▶ Fixture")
                t.send("\ue00a\n")
                self.wait(t, "Carregando mídia")
                t.send("\x1b")
                self.wait(t, "Conversar em #geral")
                t.send("Preservado")
                self.wait(t, "Preservado")
            finally:
                self.assertTrue(t.close())
            self.assertEqual(list(Path(directory).iterdir()), [])

    def test_channel_switch_cancels_late_media(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            self.serve(self.images["png"], "image/png", slow=True) as server,
        ):
            t = self.open(server, environment={"TMPDIR": directory})
            try:
                self.wait(t, "Carregando imagem")
                t.click(5, 4)
                self.wait(t, "Conteúdo do outro canal")
                t.read(2.2)
                self.assertEqual(t.stream.frames, [])
                self.assertNotIn("Fixture", "\n".join(t.screen.display))
            finally:
                self.assertTrue(t.close())
            self.assertEqual(list(Path(directory).iterdir()), [])

    def test_small_video_enlarges_to_fit_modal(self):
        for protocol in protocols("sixel", "kitty", "iterm2"):
            with (
                self.subTest(protocol=protocol),
                self.serve(self.video, "video/mp4") as server,
            ):
                t = self.open(server, protocol=protocol)
                try:
                    t.send("Rascunho\x1b\ue00a\n")
                    self.wait_frames(t, 2)
                    # Fit the 4:3 video; Kitty/iTerm2 pad the final terminal cell.
                    expected = (234 if protocol == "sixel" else 240, 176)
                    if protocol == "kitty":
                        self.wait_video_size(t, expected)
                        self.assertEqual(self.raster_size(t), (32, 24))
                        self.assert_blue_video_size(t, (234, 176))
                    else:
                        self.assertEqual(self.raster_size(t), expected)
                    self.wait(t, "Reproduzindo")
                    t.send(" ")
                    self.wait(t, "Pausado")
                    t.resize(70, 220)
                    expected = (1130 if protocol == "sixel" else 1136, 848)
                    if protocol == "kitty":
                        self.wait_video_size(t, expected)
                        self.assert_blue_video_size(t, (1130, 848))
                    else:
                        self.wait_raster(t, lambda w, h: (w, h) == expected)
                    t.send("i")
                    self.wait(t, "Propriedades")
                    self.wait(t, "32 × 24 px")
                    expected = (1128, 846 if protocol == "sixel" else 848)
                    if protocol == "kitty":
                        self.wait_video_size(t, expected)
                    else:
                        self.wait_raster(t, lambda w, h: (w, h) == expected)
                    t.send("\x1b")
                    self.wait(t, "Rascunho")
                    self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                finally:
                    self.assertTrue(t.close())

    def test_video_fits_modal_proportionally_and_resizes_while_paused(self):
        for name, filters, original in (
            ("landscape", "scale=1280:720,setsar=1", (1280, 720)),
            ("portrait", "scale=720:1280,setsar=1", (720, 1280)),
            ("anamorphic", "setsar=2", (64, 24)),
        ):
            with self.subTest(shape=name):
                path = Path(self.assets.name) / (name + ".mp4")
                subprocess.run(
                    [
                        FFMPEG,
                        "-v",
                        "error",
                        "-i",
                        str(Path(self.assets.name) / "video.mp4"),
                        "-an",
                        "-vf",
                        filters,
                        "-c:v",
                        "mpeg4",
                        "-threads",
                        "1",
                        "-y",
                        str(path),
                    ],
                    check=True,
                    capture_output=True,
                )
                with self.serve(path.read_bytes(), "video/mp4") as server:
                    t = self.open(server, protocol="kitty")
                    try:
                        self.wait_frames(t)
                        t.send("\ue00a\n")
                        self.wait_frames(t, 2)
                        scale = min(320 / original[0], 176 / original[1])
                        expected = tuple(max(1, int(n * scale)) for n in original)
                        self.wait_video_size(
                            t, ((expected[0] + 7) // 8 * 8, (expected[1] + 15) // 16 * 16)
                        )
                        self.assert_blue_video_size(t, expected)
                        t.send(" ")
                        self.wait(t, "Pausado")
                        t.resize(70, 220)
                        scale = min(1376 / original[0], 848 / original[1])
                        expected = tuple(max(1, int(n * scale)) for n in original)
                        raster = ((expected[0] + 7) // 8 * 8, (expected[1] + 15) // 16 * 16)
                        self.wait_video_size(t, raster)
                        self.assert_blue_video_size(t, expected)
                        self.wait(t, "Pausado")
                        self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                    finally:
                        self.assertTrue(t.close())

    def timeline_cells(self, terminal):
        for row, line in enumerate(terminal.screen.display):
            if "[⏸]" in line or "[▶]" in line:
                controls = list(re.finditer(r"\[([^]]*)\]", line))
                if len(controls) >= 3:
                    timeline = controls[1]
                    return [
                        terminal.screen.buffer[row][x]
                        for x in range(timeline.start() + 1, timeline.end() - 1)
                    ]
        return None

    @staticmethod
    def cell_rgb(cell):
        return tuple(int(cell.fg[i : i + 2], 16) for i in (0, 2, 4))

    @classmethod
    def is_orange(cls, cell):
        red, green, blue = cls.cell_rgb(cell)
        return red > 200 and green > 130 and blue < 140

    def test_player_bars_mouse_seek_volume_gradient_and_resize(self):
        with self.serve(self.video, "video/mp4") as server:
            t = self.open(server, protocol="kitty", environment={"KITTY_WINDOW_ID": "papo-test"})
            try:
                t.send("Rascunho controles\x1b\ue00a\n")
                self.wait_frames(t, 2)
                row, controls = self.player_controls(t)

                def no_pending_cells():
                    cells = self.timeline_cells(t)
                    return cells is not None and all(cell.data != "─" for cell in cells)

                wait_for_screen(t, no_pending_cells, "Attachment did not finish downloading")
                t.click(row, controls[0].start() + 1)
                self.wait(t, "Pausado")
                row, controls = self.player_controls(t)
                t.click(row, controls[1].end() - 1)
                self.wait(t, "3 / 3 s")

                def playhead_at_end():
                    cells = self.timeline_cells(t)
                    return cells is not None and cells[-1].data == "●"

                wait_for_screen(t, playhead_at_end, "Playhead did not move to the end")
                cells = self.timeline_cells(t)
                self.assertTrue(self.is_orange(cells[-1]))
                for cell in cells[:-1]:
                    self.assertEqual(cell.data, "━")
                    self.assertTrue(self.is_orange(cell), "played timeline is not orange")
                t.click(row, controls[1].start())
                self.wait(t, "0 / 3 s")

                def playhead_at_start():
                    cells = self.timeline_cells(t)
                    return cells is not None and cells[0].data == "●"

                wait_for_screen(t, playhead_at_start, "Playhead did not move to the start")
                cells = self.timeline_cells(t)
                self.assertTrue(self.is_orange(cells[0]))
                for cell in cells[1:]:
                    self.assertEqual(cell.data, "━")
                    red, green, blue = self.cell_rgb(cell)
                    self.assertGreaterEqual(
                        min(red, green, blue), 240, "downloaded timeline is not white"
                    )
                t.click(row, controls[0].start() + 1)
                self.wait(t, "Reproduzindo")
                row, controls = self.player_controls(t)
                t.click(row, controls[0].start() + 1)
                self.wait(t, "Pausado")

                t.resize(34, 140)
                row, controls = self.player_controls(t)
                volume = controls[2]
                t.click(row, volume.end() - 1)
                self.wait(t, "100%")
                row, controls = self.player_controls(t)
                volume = controls[2]
                cells = [
                    t.screen.buffer[row][x] for x in range(volume.start() + 1, volume.end() - 1)
                ]
                self.assertTrue(all(cell.data == "█" for cell in cells))
                colors = []
                for fraction in (0.25, 0.75, 0.95):
                    color = cells[int((len(cells) - 1) * fraction)].fg
                    colors.append(tuple(int(color[i : i + 2], 16) for i in (0, 2, 4)))
                green, yellow, red = colors
                self.assertGreater(green[1], green[0])
                self.assertGreater(green[1], green[2])
                self.assertGreaterEqual(yellow[0], 200)
                self.assertGreaterEqual(yellow[1], 180)
                self.assertLess(yellow[2], 100)
                self.assertGreater(red[0], 200)
                self.assertLess(red[1], 150)
                t.send("\x1bOA")
                self.wait(t, "100%")
                t.click(row, volume.start())
                self.wait(t, "  0%")
                t.send("\x1bOB")
                self.wait(t, "  0%")
                row, controls = self.player_controls(t)
                self.assertNotIn("█", controls[2].group(1))
                volume = controls[2]
                t.click(row, volume.start() + 1 + (len(volume.group(1)) - 1) * 3 // 4)
                self.wait(t, " 75%")
                t.send("\x1bOA" * 2)
                self.wait(t, " 85%")
                row, controls = self.player_controls(t)
                for x in range(controls[2].start() + 1, controls[2].end() - 1):
                    cell = t.screen.buffer[row][x]
                    if cell.data == "█":
                        red = int(cell.fg[:2], 16)
                        green = int(cell.fg[2:4], 16)
                        self.assertFalse(red > 200 and green < 150)
                t.send("\x1bOB" * 5)
                self.wait(t, " 60%")
                row, controls = self.player_controls(t)
                for x in range(controls[2].start() + 1, controls[2].end() - 1):
                    cell = t.screen.buffer[row][x]
                    if cell.data == "█":
                        self.assertGreater(int(cell.fg[2:4], 16), int(cell.fg[:2], 16))
                t.send("\x1bOA" * 3)
                self.wait(t, " 75%")
                t.send("m")
                self.wait(t, "Mudo")
                self.assertIn(" 75%", "\n".join(t.screen.display))
                t.send("m")

                t.send("i")
                self.wait(t, "Propriedades")
                row, controls = self.player_controls(t)
                t.click(row, controls[2].end() - 1)
                self.wait(t, "100%")
                t.resize(22, 44)
                status_row = next(i for i, line in enumerate(t.screen.display) if "Pausado" in line)
                row = status_row - 1
                tracks = list(re.finditer(r"\[([^]]*)\]", t.screen.display[row]))
                self.assertGreaterEqual(len(tracks), 2)
                t.click(row, tracks[1].start())
                t.resize(34, 140)
                self.wait(t, "  0%")
                t.send("\x1b")
                self.wait(t, "Rascunho controles")
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())

    def test_kitty_large_video_mouse_release_keyboard_and_frame_cadence(self):
        path = Path(self.assets.name) / "fast-video.mp4"
        subprocess.run(
            [
                FFMPEG,
                "-v",
                "error",
                "-f",
                "lavfi",
                "-i",
                "testsrc2=s=160x90:r=30",
                "-t",
                "8",
                "-c:v",
                "mpeg4",
                "-threads",
                "1",
                "-y",
                str(path),
            ],
            check=True,
            capture_output=True,
        )
        with self.serve(path.read_bytes(), "video/mp4") as server:
            t = self.open(
                server, protocol="kitty", environment={"TERM": "xterm-kitty"}, size=(90, 340)
            )
            try:
                self.assertIn(b"\x1b[?1006", bytes(t.output))
                self.wait(t, "▶ Fixture")
                t.send("\ue00a\n")
                self.wait_frames(t, 2)
                row, controls = self.player_controls(t)
                # Release is a distinct packet, as with a real held click. Input
                # must remain live even before it arrives, including beyond X10.
                volume = controls[2]
                self.assertGreater(volume.start(), 223)
                t.send(f"\x1b[<0;{volume.end()};{row + 1}M")
                self.wait(t, "100%")
                t.send("\x1bOB")
                self.wait(t, " 95%")
                t.send(f"\x1b[<0;{volume.end()};{row + 1}m")
                t.send("\x1b[B")
                self.wait(t, " 90%")
                t.click(row, controls[0].start() + 1)
                self.wait(t, "Pausado")
                row, controls = self.player_controls(t)
                self.assertEqual(controls[0].group(), "[▶]")
                t.click(row, controls[1].start())
                self.wait(t, "0 / 8 s")
                t.click(row, controls[0].start() + 1)
                self.wait(t, "Reproduzindo")
                row, controls = self.player_controls(t)
                self.assertEqual(controls[0].group(), "[⏸]")
                start = len(t.stream.frames)
                deadline = time.monotonic() + 3
                while time.monotonic() < deadline:
                    t.read(0.01)
                frames = len(t.stream.frames) - start
                self.assertGreaterEqual(frames, 60, f"Only {frames} frames in three seconds")
                for header, _ in t.stream.kitty_frames:
                    self.assertLessEqual(int(header[b"s"]), 160)
                    self.assertLessEqual(int(header[b"v"]), 96)
                t.click(row, controls[2].start())
                self.wait(t, "  0%")
                t.send("\x1bOA")
                self.wait(t, "  5%")
            finally:
                self.assertTrue(t.close())

    def test_video_modal_frames_pause_seek_resize_and_return(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            self.serve(self.video, "video/mp4") as server,
        ):
            t = self.open(server, environment={"TMPDIR": directory})
            try:
                self.wait(t, "▶ Fixture")
                t.send("Rascunho")
                t.send("\x1b")
                t.send("\ue00a\n")
                self.wait_frames(t, 2)
                self.wait(t, "Reproduzindo")
                t.send(" ")
                self.wait(t, "Pausado")
                t.send("\x1bOC\x1bOA")
                t.send("m")
                before_resize = len(t.stream.frames)
                t.resize(28, 100)
                self.wait_frames(t, before_resize + 1)
                self.wait(t, "Pausado")
                t.send("\x1b")
                self.wait(t, "Rascunho")
                self.assertFalse(
                    any(r[0] != "GET" for r in server.requests if "/attachments/" in r[1])
                )
            finally:
                self.assertTrue(t.close())
            self.assertEqual(list(Path(directory).iterdir()), [])

    def test_video_keyboard_seek_steps_and_limits_while_paused(self):
        path = Path(self.assets.name) / "seek-video.mp4"
        subprocess.run(
            [
                FFMPEG,
                "-v",
                "error",
                "-f",
                "lavfi",
                "-i",
                "testsrc2=s=32x24:r=10",
                "-t",
                "20",
                "-c:v",
                "mpeg4",
                "-g",
                "100",
                "-threads",
                "1",
                "-y",
                str(path),
            ],
            check=True,
            capture_output=True,
        )
        with self.serve(path.read_bytes(), "video/mp4") as server:
            t = self.open(server, protocol="kitty")
            try:
                t.resize(34, 140)
                t.send("\ue00a\n")
                self.wait_frames(t, 2)
                t.send(" ")
                self.wait(t, "Pausado")
                row, controls = self.player_controls(t)
                t.click(row, controls[1].start())
                self.wait(t, "0 / 20 s")
                # One-second steps must work between keyframes too. Both
                # cursor-key encodings retain their five-second steps.
                for keys, position in (
                    (",", 0),
                    (".", 1),
                    ("...", 4),
                    (",", 3),
                    (",,,", 0),
                    ("<", 0),
                    (">", 1),
                    (">>>", 4),
                    ("<", 3),
                    ("<<<", 0),
                    ("\x1bOD", 0),
                    ("\x1bOC", 5),
                    ("\x1b[C\x1b[C", 15),
                    ("\x1b[D", 10),
                    ("\x1bOD\x1bOD\x1bOD", 0),
                    ("\x1bOC" * 5, 20),
                    (".", 20),
                    (",", 19),
                    (".", 20),
                    (">", 20),
                    ("<", 19),
                    (">", 20),
                    ("\x1b[D", 15),
                ):
                    with self.subTest(position=position, keys=repr(keys)):
                        t.send(keys)
                        self.wait(t, f"Pausado · {position} / 20 s")
                        _, controls = self.player_controls(t)
                        self.assertEqual(controls[0].group(), "[▶]")
                t.click(row, controls[1].start())
                self.wait(t, "Pausado · 0 / 20 s")
                t.send(" ")
                self.wait(t, "Reproduzindo")
                t.send("...")
                self.wait(t, "Reproduzindo · 3 / 20 s")
                t.send(",,")
                self.wait(t, "Reproduzindo · 1 / 20 s")
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
            finally:
                self.assertTrue(t.close())

    def test_invalid_video_retry_restores_controls_and_preserves_draft(self):
        with (
            tempfile.TemporaryDirectory() as directory,
            self.serve(b"not a video", "video/mp4") as server,
        ):
            t = self.open(server, protocol="kitty", environment={"TMPDIR": directory})
            try:
                t.resize(34, 140)
                # Finish the failed cover before opening the player: both paths
                # must share the downloaded file even when its decode fails.
                self.wait(t, "Imagem inválida")
                t.send("Rascunho retry\x1b\ue00a\n")
                self.wait(t, "Vídeo inválido ou codec indisponível")
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 1)
                parent = server.api_handler

                def route(method, path, body):
                    if "/attachments/" in path:
                        return 200, self.video, None, None, "video/mp4"
                    return parent(method, path, body)

                server.api_handler = route
                t.send("\n")
                self.wait_frames(t, 2)
                self.wait(t, "Reproduzindo")
                row, controls = self.player_controls(t)
                t.click(row, controls[0].start() + 1)
                self.wait(t, "Pausado")
                t.click(row, controls[2].end() - 1)
                self.wait(t, "100%")
                t.send("m")
                self.wait(t, "Mudo")
                t.send("\x1b")
                self.wait(t, "Rascunho retry")
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), 2)
            finally:
                self.assertTrue(t.close())
            self.assertEqual(list(Path(directory).iterdir()), [])

    def test_video_end_keeps_last_frame_and_can_seek_without_new_http(self):
        with self.serve(self.video, "video/mp4") as server:
            t = self.open(server)
            try:
                self.wait_frames(t)
                t.send("\ue00a")
                self.wait(t, "Foco: Seleção")
                t.send("\n")
                self.wait_frames(t, 2)
                self.wait(t, "Pausado")
                self.assertIn("3 / 3 s", "\n".join(t.screen.display))
                requests = sum("/attachments/" in r[1] for r in server.requests)
                t.send("\x1bOD")
                t.send(" ")
                self.wait(t, "Reproduzindo")
                self.assertEqual(sum("/attachments/" in r[1] for r in server.requests), requests)
            finally:
                self.assertTrue(t.close())

    def test_cards_inline_fields_and_resize(self):
        with HistoryMock(count=1) as server:
            server.messages[0]["content"] = None
            server.messages[0]["embeds"] = [
                {
                    "title": "Card",
                    "color": "#00b0f4",
                    "author": {"name": "Author"},
                    "fields": [
                        {"name": str(i), "value": "Value" + str(i), "inline": True}
                        for i in range(3)
                    ],
                    "footer": {"text": "Footer"},
                }
            ]
            t = self.open(server, sixel=False)
            try:
                t.resize(35, 120)
                t.send("\x1bOH")
                self.wait(t, "Value0")
                self.assertTrue(
                    any(
                        "Value0" in line and "Value1" in line and "Value2" in line
                        for line in t.screen.display
                    )
                )
                display = "\n".join(t.screen.display)
                self.assertNotIn("Sem conteúdo textual", display)
                self.assertNotIn("Rodapé:", display)
                bar_y, bar_x = next(
                    (y, line.index("▎"))
                    for y, line in enumerate(t.screen.display)
                    if "Card" in line
                )
                bar = t.screen.buffer[bar_y][bar_x]
                body = t.screen.buffer[bar_y][bar_x + 2]
                outside = t.screen.buffer[bar_y][bar_x - 1]
                self.assertEqual(bar.bg, body.bg)
                self.assertNotEqual(body.bg, outside.bg)
                self.assertNotEqual(bar.fg, body.fg)
                self.assertTrue(
                    all(
                        t.screen.buffer[y][bar_x].data == "▎"
                        for y, line in enumerate(t.screen.display)
                        if "Author" in line or "Footer" in line
                    )
                )
                for word in ("Author", "Footer"):
                    y, x = next(
                        (y, line.index(word))
                        for y, line in enumerate(t.screen.display)
                        if word in line
                    )
                    self.assertFalse(t.screen.buffer[y][x].bold)
                    self.assertNotEqual(t.screen.buffer[y][x].fg, body.fg)
                t.resize(35, 44)
                self.wait(t, "Value0")
                self.assertFalse(
                    any("Value0" in line and "Value1" in line for line in t.screen.display)
                )
                self.wait(t, "Footer")
                self.assertNotIn("Rodapé:", "\n".join(t.screen.display))
            finally:
                self.assertTrue(t.close())


if __name__ == "__main__":
    test_main(2, verbosity=2)
