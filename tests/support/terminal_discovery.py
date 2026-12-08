"""Full R8 UI with synthetic HTTP/WS fixtures."""

import re
import time
import unittest
from history_mock import CHANNEL
from terminal_support import UNREAD_DOTS, Terminal, wait_for_screen


def selected_list(name):
    """A conversation list's tab while it is selected, with or without its unread dot."""
    return re.compile(rf"\[{name}(?: [{UNREAD_DOTS}])?\]")


class R8Terminal(unittest.TestCase):
    def notification_target(self, server, count, index):
        server.count = count
        server.messages = [server.message(i) for i in range(1, count + 1)]
        target = server.messages[index - 1]
        server.notifications[0].update(
            message_id=target["id"],
            channel_id=target["channel_id"],
            message_content="Notificação de destino",
            author_id=target["author_id"],
        )
        return target

    def open_notification_target(self, terminal):
        terminal.send("\x04")
        self.wait(terminal, "Notificação de destino")
        terminal.send("\n")
        self.wait(terminal, "Detalhes da notificação")
        row = next(
            i for i, line in enumerate(terminal.screen.display) if "[Abrir conversa]" in line
        )
        terminal.click(row, terminal.screen.display[row].index("[Abrir conversa]") + 2)

    def assert_centered_target(self, terminal, content):
        self.wait(terminal, content)
        self.wait(terminal, "Foco: Seleção")
        terminal.read(0.2)
        row = next(i for i, line in enumerate(terminal.screen.display) if content in line)
        # At 100x32, the history viewport is rows 8..22 and its border is x=27.
        self.assertLessEqual(abs(row - 15), 2, "Target must be centered in history")
        self.assertIn(terminal.screen.buffer[row][27].data, ("x", "│"))
        text_column = terminal.screen.display[row].index(content)
        self.assertNotEqual(
            terminal.screen.buffer[row][27].fg, terminal.screen.buffer[row][text_column].fg
        )

    def wait(self, t, text):
        end = time.monotonic() + 7
        while text not in "\n".join(t.screen.display) and time.monotonic() < end:
            t.read(0.03)
        self.assertIn(text, "\n".join(t.screen.display))

    def assert_initial_history_only(self, server, channel=CHANNEL):
        reads = [r[1] for r in server.requests if "/messages" in r[1]]
        self.assertEqual(len(reads), 1)
        self.assertIn(channel, reads[0])

    def login(self, server, opened="Canais", **kwargs):
        """Sign in and wait for the list that opens: a restart opens the last one used."""
        before = sum("/messages" in r[1] for r in server.requests)
        t = Terminal(**kwargs)
        self.addCleanup(t.close)
        t.send(server.url + "\tjosé\tSynthetic!123\n")
        # The selected tab gets its dot with the unread messages, which can come before this
        # looks at the screen: a tab without one may never be there to see. The channel list
        # can also show for a moment before the last list used is restored.
        tab = selected_list(opened)
        wait_for_screen(
            t,
            lambda: tab.search("\n".join(t.screen.display)),
            f"The {opened} list did not open",
            seconds=7,
        )
        if opened == "Canais":
            self.wait(t, "DMs")
            self.wait(t, "Categoria")
        else:
            self.wait(t, "Canais")
        end = time.monotonic() + 5
        while (
            sum("/messages" in r[1] for r in server.requests) == before and time.monotonic() < end
        ):
            t.read(0.03)
        self.assertEqual(sum("/messages" in r[1] for r in server.requests), before + 1)
        t.read(0.1)
        return t
