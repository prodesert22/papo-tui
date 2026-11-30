"""The Linux console (TERM=linux) through a PTY and synthetic HTTP: focus colors, glyphs and emoji."""

from test_context import main as test_main

from test_context import argument

import re
import tempfile
import time
import unittest
from pathlib import Path

import terminal_support as test_terminal
from history_mock import HistoryMock
from member_mock import MemberMock
from server_admin_mock import ServerAdminMock

BINARY = Path(argument(0))

# Glyphs of the console fonts the interface may use (Lat2-Terminus16, the
# usual default): ASCII, Latin letters, box drawing and a few symbols.
CONSOLE_SYMBOLS = set("·×—–‹›…•←↑→↓─│┌┐└┘├┤┬┴┼━█░▒■▲▼▶◀●")


def drawable(character):
    point = ord(character)
    return point < 0x250 or character in CONSOLE_SYMBOLS


class LinuxConsole(unittest.TestCase):
    def setUp(self):
        self.root = tempfile.TemporaryDirectory(prefix="papo-console-")
        self.addCleanup(self.root.cleanup)
        self.environment = {
            "XDG_CONFIG_HOME": self.root.name,
            "XDG_STATE_HOME": str(Path(self.root.name, "state")),
        }
        previous = test_terminal.BINARY
        test_terminal.BINARY = str(BINARY.resolve())
        self.addCleanup(setattr, test_terminal, "BINARY", previous)

    def screen(self, t):
        return "\n".join(t.screen.display)

    def wait(self, t, predicate, timeout=8):
        deadline = time.monotonic() + timeout
        while not predicate() and time.monotonic() < deadline:
            t.read(0.03)
        self.assertTrue(predicate(), self.screen(t))

    def wait_text(self, t, text):
        self.wait(t, lambda: text in self.screen(t))

    def open(self, server, size=None):
        t = test_terminal.Terminal(environment=self.environment, terminal_type="linux")
        self.addCleanup(lambda: t.close() if t.process.poll() is None else None)
        if size:
            t.resize(*size)
        t.send(server.url + "\tjosé\tSynthetic!123\n")
        self.wait_text(t, "Conversar em #geral")
        return t

    def cells(self, t):
        for y in range(t.screen.lines):
            for x in range(t.screen.columns):
                yield y, x, t.screen.buffer[y][x]

    def assert_readable(self, t, where):
        """No text shares its background's color; text on a fill is plain black."""
        for y, x, cell in self.cells(t):
            if not cell.data.strip():
                continue
            self.assertNotEqual(
                cell.fg, cell.bg, f"{where}: {cell.data!r} at {y},{x} vanishes\n{self.screen(t)}"
            )
            if cell.bg not in ("default", "black"):
                self.assertEqual(
                    (cell.fg, cell.bold),
                    ("black", False),
                    f"{where}: {cell.data!r} at {y},{x} on {cell.bg}\n{self.screen(t)}",
                )

    def assert_drawable(self, t, where):
        missing = {cell.data for _, _, cell in self.cells(t) if not all(map(drawable, cell.data))}
        self.assertFalse(missing, f"{where}: no console glyph for {missing}\n{self.screen(t)}")

    def test_focus_fill_keeps_black_text_at_every_stop(self):
        with HistoryMock(count=6) as server:
            t = self.open(server)
            try:
                self.assert_readable(t, "server tabs")
                filled = 0
                for stop in range(12):
                    t.send("\t")
                    t.read(0.2)
                    self.assert_readable(t, f"Tab {stop + 1}")
                    filled += any(cell.bg == "brown" for _, _, cell in self.cells(t))
                self.assertGreaterEqual(filled, 8, "focused buttons lost their fill")
                t.send("\x13")
                self.wait_text(t, "Configurações")
                self.assert_readable(t, "settings")
            finally:
                self.assertTrue(t.close())

    def focus(self, t):
        for line in reversed(t.screen.display):
            match = re.search(r"Foco: ([^●│x]+?)\s{2}", line)
            if match:
                return match.group(1).strip()
        return None

    def test_shift_tab_moves_the_focus_back(self):
        # The console keymap sends CSI Z for Shift+Tab, which its terminal
        # description leaves unnamed; it once arrived as the start of a paste.
        with HistoryMock(count=2) as server:
            t = self.open(server)
            try:
                self.wait(t, lambda: self.focus(t) is not None)
                start = self.focus(t)
                t.send("\t")
                self.wait(t, lambda: self.focus(t) not in (None, start))
                t.send("\x1b[Z")
                self.wait(t, lambda: self.focus(t) == start)
                t.send("\x1b[Z")
                self.wait(t, lambda: self.focus(t) not in (None, start))
            finally:
                self.assertTrue(t.close())

    def test_the_focused_member_takes_the_focus_fill(self):
        # The focus area is as black as the panel on the console: without a
        # fill the focused member could not be told from the others.
        names = ("Álice", "Bia", "Carol", "Dani", "Zed")
        with MemberMock() as server:
            t = self.open(server)
            try:
                t.send("\x15")
                self.wait_text(t, "Membros (")
                self.wait_text(t, "Álice")

                def filled():
                    return [
                        name
                        for y in range(t.screen.lines)
                        for name in names
                        if name in t.screen.display[y]
                        and t.screen.buffer[y][t.screen.display[y].index(name)].bg == "brown"
                    ]

                # Down from the search and the grouping reaches the first member.
                for _ in range(4):
                    if filled():
                        break
                    t.send("\x1b[B")
                    t.read(0.3)
                self.assertEqual(filled(), ["Álice"], self.screen(t))
                t.send("\x1b[B")
                self.wait(t, lambda: filled() == ["Bia"])
                self.assert_readable(t, "member drawer")
            finally:
                self.assertTrue(t.close())

    def test_help_leaves_out_the_keys_the_console_cannot_send(self):
        with HistoryMock(count=2) as server:
            t = self.open(server, size=(40, 100))
            try:
                t.send("\x1f")
                self.wait_text(t, "Ajuda global")
                # Word keys: Ctrl+W stays, the Ctrl and Ctrl+Shift arrows do not.
                # The key column wraps long keys, so rows are found by their function.
                t.send("palavra")
                self.wait_text(t, "Apagar a palavra anterior")
                screen = self.screen(t)
                self.assertNotIn("Mover o cursor por palavras", screen)
                self.assertNotIn("Selecionar texto por palavras", screen)
                t.send("\x7f" * len("palavra") + "Copiar a seleção")
                self.wait_text(t, "Buscar: Copiar a seleção")
                t.read(0.3)
                self.assertNotIn("sem seleção, copiar o campo", self.screen(t))
                # Shift+Enter is Enter there: the help names Ctrl+N with it.
                t.send("\x7f" * len("Copiar a seleção") + "Quebrar linha na")
                self.wait_text(t, "Quebrar linha na descrição")
                self.assertIn("Ctrl+N", self.screen(t))
            finally:
                self.assertTrue(t.close())

    def test_the_members_search_cursor_is_a_console_glyph(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            try:
                for _ in range(8):
                    if "Foco: Servidores" in self.screen(t):
                        break
                    t.send("\x1b[A")
                    t.read(0.1)
                self.wait_text(t, "Foco: Servidores")
                t.send("m")
                self.wait_text(t, "Configurações do servidor")
                t.send("\n")
                self.wait_text(t, "Visão geral")
                for _ in range(8):
                    if "< Membros >" in self.screen(t):
                        break
                    t.send("\x1b[C")
                    t.read(0.2)
                self.wait_text(t, "< Membros >")
                t.send("\x1b[B")
                t.send("Bi")
                self.wait_text(t, "Buscar: Bi_")
                self.assertNotIn("▏", self.screen(t))
            finally:
                self.assertTrue(t.close())

    def test_an_initial_skips_an_emoji_that_opens_the_name(self):
        # The console writes the emoji as its :name:, whose colon made the initial.
        with HistoryMock(count=2) as server:
            route = server.route

            def named(method, path, body):
                answer = route(method, path, body)
                if path.split("?")[0].endswith("/user_summary_batch") and answer:
                    for user in answer[1] or []:
                        if user.get("nickname") == "Apelido":
                            user["nickname"] = "😀 Ana"
                return answer

            server.api_handler = named
            t = self.open(server)
            try:
                self.wait_text(t, "Ana ·")
                line = next(line for line in t.screen.display if "Ana ·" in line)
                before = line[: line.index("Ana ·")].split(":grinning:")[0]
                self.assertNotIn(":", before, line)
                self.assertIn("A", before.strip(" │"), line)
            finally:
                self.assertTrue(t.close())

    def test_interface_draws_only_console_glyphs(self):
        with HistoryMock(count=6) as server:
            t = self.open(server, size=(30, 120))
            try:
                screen = self.screen(t)
                for label in ("[/]", "[Fix]", "[@]", "[+]", "[:)]", "◀ voz", "[*]"):
                    self.assertIn(label, screen)
                # With 8 colors no fill tells the Canais/DMs tabs apart: both
                # keep their brackets, on the cells themselves, with the unread
                # dot of the channels right after the first.
                tabs = "".join(t.screen.buffer[2][column].data for column in range(2, 17))
                self.assertEqual((tabs[:8], tabs[10:]), ("[Canais]", "[DMs]"), tabs)
                self.wait_text(t, "Tab / Shift+Tab: mudar foco")
                self.assertNotIn("Alt +", self.screen(t))
                self.assert_drawable(t, "conversation")
                t.send("\x07")
                self.wait_text(t, "Ajuda do contexto")
                self.assert_drawable(t, "help")
                t.send("\x1b")
                t.send("\x13")
                self.wait_text(t, "Configurações")
                self.assert_drawable(t, "settings")
            finally:
                self.assertTrue(t.close())

    def test_emojis_show_as_names_and_send_unchanged(self):
        server = HistoryMock(count=6)
        server.messages[-1]["content"] = "Oi 😂 tudo"
        server.messages[-1]["reactions"] = [{"unicode": "😂", "emoji_id": None, "count": 2}]
        with server:
            t = self.open(server)
            try:
                self.wait_text(t, "Oi :joy: tudo")
                self.assertIn("[:joy: 2]", self.screen(t))
                self.assert_drawable(t, "history")
                t.send("\t" * 5)
                self.wait_text(t, "Foco: Mensagem")
                t.send("\x05")
                self.wait_text(t, "Emojis · Esc voltar")
                t.send("chorando de rir")
                # The Portuguese name finds the emoji, which is listed by its own name.
                self.wait(t, lambda: ":joy:" in self.screen(t).split("Buscar:")[1])
                self.assert_drawable(t, "emoji list")
                self.assert_readable(t, "emoji list")
                t.send("\t\t\n")
                self.wait_text(t, "> :joy:")
                t.send("\n")
                self.wait(t, lambda: len(server.sent_messages) == 1)
                self.assertEqual(server.sent_messages[0]["content"], "😂")
            finally:
                self.assertTrue(t.close())


if __name__ == "__main__":
    test_main()
