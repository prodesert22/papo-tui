"""Marcar como lido in the channel, DM and server tab menus, against synthetic servers."""

from test_context import main as test_main

import unittest

from history_mock import OTHER, uuid
from r8_mock import AUTHOR, DM, R8Mock
from terminal_support import UNREAD_DOT, Terminal, wait_for_screen
from wcwidth import wcswidth


class MarkRead(unittest.TestCase):
    def wait(self, terminal, text, seconds=8):
        wait_for_screen(
            terminal,
            lambda: text in "\n".join(terminal.screen.display),
            "Missing text: " + text,
            seconds=seconds,
        )

    def title(self, terminal, expected):
        wait_for_screen(
            terminal,
            lambda: terminal.screen.title == expected,
            f"Expected terminal title {expected!r}, got {terminal.screen.title!r}",
            seconds=8,
        )

    def open(self, server):
        terminal = Terminal()
        self.addCleanup(lambda: self.assertTrue(terminal.close()))
        terminal.resize(36, 120)
        self.title(terminal, "Papo TUI")
        terminal.send(server.url + "\tjosé\tSynthetic!123\n")
        self.wait(terminal, "Conversar em #")
        return terminal

    @staticmethod
    def read_everything(server):
        """Start without news: the fixture's channels and DM are already read."""
        for conversation in server.channels + server.dms:
            if conversation.get("last_message"):
                conversation["last_read_message"] = conversation["last_message"]["id"]
        for dm in server.dms:
            dm["unread_count"] = 0
        for n in server.notifications:
            n["read"] = True

    def right_click(self, terminal, text, first_row=0, last_row=None):
        def target():
            for row, line in enumerate(terminal.screen.display):
                if row >= first_row and (last_row is None or row <= last_row) and text in line:
                    return row, line
            return None

        wait_for_screen(terminal, lambda: target() is not None, "Missing text: " + text)
        row, line = target()
        column = wcswidth(line[: line.index(text)]) + 1
        terminal.send(f"\x1b[<2;{column};{row + 1}M\x1b[<2;{column};{row + 1}m")

    def left_click(self, terminal, text, last_row=None):
        def target():
            for row, line in enumerate(terminal.screen.display):
                if (last_row is None or row <= last_row) and text in line:
                    return row, line
            return None

        wait_for_screen(terminal, lambda: target() is not None, "Missing text: " + text)
        row, line = target()
        terminal.click(row, wcswidth(line[: line.index(text)]) + 1)

    def row_of(self, terminal, text):
        self.wait(terminal, text)
        return next(y for y, line in enumerate(terminal.screen.display) if text in line)

    def assert_menu(self, terminal, *labels):
        """The open menu lists labels on consecutive rows, in this order."""
        rows = [self.row_of(terminal, label) for label in labels]
        self.assertEqual(rows, list(range(rows[0], rows[0] + len(rows))), labels)

    def screen(self, terminal):
        return "\n".join(terminal.screen.display)

    def news(self, server, channel, n, content):
        message = dict(server.message(n), channel_id=channel, author_id=AUTHOR, content=content)
        server.emit(dict(message, type="message"))
        return message

    def test_channel_menu_marks_only_that_channel_without_reading_its_history(self):
        with R8Mock(count=0) as server:
            self.read_everything(server)
            terminal = self.open(server)
            self.title(terminal, "geral | Comunidade")
            # Nothing new: the menu keeps its usual first option.
            self.right_click(terminal, "# outro", first_row=4)
            self.assert_menu(terminal, "Silenciar canal…", "Notificações…")
            self.assertNotIn("Marcar como lido", self.screen(terminal))
            terminal.send("\x1b")
            wait_for_screen(
                terminal,
                lambda: "Notificações…" not in "\n".join(terminal.screen.display),
                "The channel menu did not close",
            )
            message = self.news(server, OTHER, 10, "Novidade no outro")
            self.title(terminal, "● geral | Comunidade")
            self.right_click(terminal, "# outro", first_row=4)
            self.assert_menu(terminal, "Marcar como lido", "Silenciar canal…", "Notificações…")
            terminal.send("\r")
            wait_for_screen(
                terminal,
                lambda: (OTHER, message["id"]) in server.channel_reads,
                "#outro was not marked read up to its newest message",
            )
            self.title(terminal, "geral | Comunidade")
            self.assertEqual(server.channel_reads, [(OTHER, message["id"])])
            self.assertFalse(
                any(f"/channels/{OTHER}/messages" in path for _, path, *_ in server.requests),
                "Marking a channel read loaded its history",
            )
            # Read now: the option is gone again.
            self.right_click(terminal, "# outro", first_row=4)
            self.wait(terminal, "Notificações…")
            self.assertNotIn("Marcar como lido", self.screen(terminal))

    def test_dm_menu_marks_the_conversation_and_keeps_fechar_dm(self):
        with R8Mock(count=0) as server:
            self.read_everything(server)
            terminal = self.open(server)
            message = self.news(server, DM, 11, "Oi de novo")
            self.title(terminal, "● geral | Comunidade")
            self.left_click(terminal, "DMs", last_row=4)
            self.wait(terminal, "Bia")
            self.right_click(terminal, "Bia", first_row=3)
            self.assert_menu(terminal, "Marcar como lido", "Fechar DM")
            terminal.send("\r")
            wait_for_screen(
                terminal,
                lambda: (DM, message["id"]) in server.channel_reads,
                "The DM was not marked read",
            )
            self.title(terminal, "geral | Comunidade")
            self.assertIn(DM, [dm["id"] for dm in server.dms])

    def test_server_menu_marks_every_conversation_and_notification(self):
        with R8Mock(count=0) as server:
            self.read_everything(server)
            terminal = self.open(server)
            first = self.news(server, OTHER, 12, "Novidade 1")
            # Not in the open #geral, where it could be seen and read on its own.
            mention = self.news(server, DM, 13, "Olá @mention(<@" + uuid(1) + ">) na DM")
            row = dict(
                id=uuid(4100),
                message_id=mention["id"],
                channel_id=DM,
                author_id=AUTHOR,
                message_content=mention["content"],
                read=False,
                created_at=mention["created_at"],
            )
            server.notifications.append(row)
            server.emit(
                dict(
                    type="new_notification",
                    id=row["id"],
                    user_id=AUTHOR,
                    message_id=mention["id"],
                    message_content=mention["content"],
                )
            )
            self.title(terminal, "● geral | Comunidade (1)")
            # The DM list loads after the channels and the history: until it is
            # listed, with its dot on the DMs tab, a server's read cannot cover it.
            self.wait(terminal, f"DMs {UNREAD_DOT}")
            self.right_click(terminal, "Comunidade", last_row=1)
            # The settings stay first, so the menu key and Enter keep opening them.
            self.assert_menu(
                terminal, "Configurações do servidor", "Marcar como lido", "Remover servidor"
            )
            asked = len(server.requests)
            terminal.send("\x1bOB\r")
            try:
                wait_for_screen(
                    terminal,
                    lambda: (
                        {(OTHER, first["id"]), (DM, mention["id"])} <= set(server.channel_reads)
                    ),
                    "Not every conversation was marked read",
                )
            except AssertionError as error:
                # Said once the wait is over, with what the server got by then.
                raise AssertionError(
                    f"reads {server.channel_reads}; requests since the menu: "
                    f"{[tuple(r[:2]) for r in server.requests[asked:]]}"
                ) from error
            wait_for_screen(terminal, lambda: row["read"], "The mention notification stayed unread")
            self.title(terminal, "geral | Comunidade")
            self.right_click(terminal, "Comunidade", last_row=1)
            self.wait(terminal, "Remover servidor")
            self.assertNotIn("Marcar como lido", self.screen(terminal))
            # Each conversation is read once: nothing is sent again on its own.
            reads = list(server.channel_reads)
            terminal.read(0.5)
            self.assertEqual(server.channel_reads, reads)


if __name__ == "__main__":
    test_main(1)
