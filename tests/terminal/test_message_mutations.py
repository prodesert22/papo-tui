"""Edit/delete interactions through the actual TUI and synthetic backend."""

from test_context import main as test_main

import base64
from pathlib import Path
import re
import tempfile
import unittest
from history_mock import CHANNEL, uuid
from interaction_mock import InteractionMock
import terminal_interactions as interactions
from terminal_support import hyperlink_runs


class MessageMutations(unittest.TestCase):
    screen = interactions.MessageInteractions.screen
    wait = interactions.MessageInteractions.wait
    editor_text = interactions.MessageInteractions.editor_text
    click = interactions.MessageInteractions.click
    open = interactions.MessageInteractions.open
    right_click = interactions.MessageInteractions.right_click
    settled = interactions.MessageInteractions.settled

    def own(self, server, index=-1):
        server.messages[index]["author_id"] = uuid(1)
        return server.messages[index]

    def edit_from_menu(self, terminal, content):
        self.right_click(terminal, content)
        self.wait(terminal, "Editar mensagem")
        self.click(terminal, "Editar mensagem")
        self.wait(terminal, "Editando mensagem")

    def confirm_delete(self, terminal, content):
        self.right_click(terminal, content)
        self.click(terminal, "Excluir mensagem")
        self.wait(terminal, "Excluir mensagem?")
        terminal.send("\x1bOB\n")

    def test_empty_input_up_edits_latest_own_message_and_enter_uses_put(self):
        with InteractionMock() as server:
            self.own(server, 0)
            target = self.own(server, 1)
            target["embeds"] = []
            server.mutation_broadcast = False  # REST confirmation must suffice.
            terminal = self.open(server)
            try:
                self.settled(terminal, lambda: bool(server.peers))
                terminal.send("x\x03\x1bOA")
                self.wait(terminal, "Editando mensagem")
                self.assertIn("Mensagem 0002", self.editor_text(terminal))
                terminal.send("\x03Olá, edição!\x0eSegunda linha\n")
                self.settled(terminal, lambda: "Editando mensagem" not in self.screen(terminal))
                self.wait(terminal, "Olá, edição!")
                # The history shows the edit before the request leaves: wait for the server.
                self.settled(terminal, lambda: bool(server.mutation_calls))
                self.assertEqual(
                    server.mutation_calls,
                    [("PUT", target["id"], {"content": "Olá, edição!\nSegunda linha"})],
                )
                self.assertEqual(server.message_count, 0)
                self.assertEqual(target["embeds"], [])
                self.assertNotIn("Olá", self.editor_text(terminal))
                # The confirmed body is applied as is: with realtime open, the
                # history is not reloaded after the edit. A reload would start
                # right after the answer, within the observed interval.
                self.wait(terminal, "Mensagem editada")
                terminal.read(0.5)
                put = next(i for i, r in enumerate(server.requests) if r[0] == "PUT")
                self.assertEqual(
                    [r[1] for r in server.requests[put:] if r[0] == "GET" and "/messages" in r[1]],
                    [],
                )
            finally:
                self.assertTrue(terminal.close())

    def test_up_with_text_and_without_own_messages_does_not_start_edit(self):
        with InteractionMock() as server:
            terminal = self.open(server)
            try:
                terminal.send("Draft\x1bOA")
                self.assertNotIn("Editando mensagem", self.screen(terminal))
                self.assertIn("Draft", self.editor_text(terminal))
                terminal.send("\x03\x1bOA")
                self.wait(terminal, "Nenhuma mensagem própria")
                self.assertEqual(server.mutation_calls, [])
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(terminal.close())

    def test_keyboard_and_mouse_menu_edit_restore_draft_on_escape(self):
        with InteractionMock(count=1) as server:
            self.own(server)
            terminal = self.open(server)
            try:
                terminal.resize(32, 140)
                terminal.send("Preserved draft\x1bOA")
                self.assertNotIn("Editando mensagem", self.screen(terminal))
                terminal.send("\ue00am")
                self.wait(terminal, "Editar mensagem")
                self.wait(terminal, "Excluir mensagem")
                terminal.send("\x1bOB" * 6 + "\n")  # Editar follows the content group.
                self.wait(terminal, "Editando mensagem")
                self.assertIn("Mensagem 0001", self.editor_text(terminal))
                terminal.send("\x03Discarded edit\x1b")
                self.assertNotIn("Editando mensagem", self.screen(terminal))
                self.assertIn("Preserved draft", self.editor_text(terminal))
                self.wait(terminal, "Foco: Mensagem")
                self.edit_from_menu(terminal, "Mensagem 0001")
                terminal.resize(24, 60)
                self.wait(terminal, "Editando mensagem")
                terminal.send("\x1b")
                self.assertIn("Preserved draft", self.editor_text(terminal))
                self.assertEqual(server.mutation_calls, [])
            finally:
                self.assertTrue(terminal.close())

    def test_edit_option_is_absent_for_other_author_and_unbounded_content_is_refused(self):
        with InteractionMock(count=2) as server:
            target = self.own(server, 0)
            target["content"] = "Long own message " + "x" * 2049
            terminal = self.open(server)
            try:
                self.right_click(terminal, "Mensagem 0002")
                self.wait(terminal, "Excluir mensagem")
                self.assertNotIn("Editar mensagem", self.screen(terminal))
                terminal.send("\x1b")
                # The shortcut considers the newest own message in the loaded
                # window even when it does not fit the editable buffer.
                terminal.send("x\x03\x1bOA")
                self.wait(terminal, "Mensagem excede o limite")
                self.assertNotIn("Editando mensagem", self.screen(terminal))
                self.assertEqual(server.mutation_calls, [])
            finally:
                self.assertTrue(terminal.close())

    def test_edit_errors_keep_buffer_and_never_retry_automatically(self):
        for code in (403, 429, 500):
            with self.subTest(code=code), InteractionMock(count=1) as server:
                self.own(server)
                server.mutation_status = code
                terminal = self.open(server)
                try:
                    self.edit_from_menu(terminal, "Mensagem 0001")
                    terminal.send("\x03Preserved edit\n")
                    self.wait(
                        terminal,
                        "Sem permissão"
                        if code == 403
                        else "Limite de requisições"
                        if code == 429
                        else "Alteração sem confirmação",
                    )
                    self.assertIn("Preserved edit", self.editor_text(terminal))
                    self.assertIn("Editando mensagem", self.screen(terminal))
                    terminal.read(0.4)
                    self.assertEqual(len(server.mutation_calls), 1)
                    if code == 403:
                        server.mutation_status = None
                        terminal.send("\n")
                        self.settled(
                            terminal, lambda: "Editando mensagem" not in self.screen(terminal)
                        )
                        # The edit leaves the editor as its request is sent, before it arrives.
                        self.settled(terminal, lambda: len(server.mutation_calls) >= 2)
                        self.assertEqual(len(server.mutation_calls), 2)
                    else:
                        terminal.send("\x1b")
                    self.assertEqual(server.message_count, 0)
                finally:
                    self.assertTrue(terminal.close())

    def test_empty_edit_asks_to_delete_and_cancel_keeps_editing_and_the_reply_draft(self):
        with InteractionMock(count=1) as server:
            self.own(server)
            terminal = self.open(server)
            try:
                terminal.resize(32, 140)
                terminal.send("Reply draft")
                self.right_click(terminal, "Mensagem 0001")
                self.click(terminal, "Responder")
                self.wait(terminal, "Respondendo a")
                self.edit_from_menu(terminal, "Mensagem 0001")
                terminal.send("\x03")
                self.wait(terminal, "Novo texto da mensagem")
                terminal.send("\n")
                self.wait(terminal, "Excluir mensagem?")
                self.assertEqual(server.mutation_calls, [])
                terminal.send("\n")  # Cancel is selected initially.
                self.settled(terminal, lambda: "Excluir mensagem?" not in self.screen(terminal))
                self.assertIn("Editando mensagem", self.screen(terminal))
                self.assertIn("Novo texto da mensagem", self.screen(terminal))
                terminal.send("\n")
                self.wait(terminal, "Excluir mensagem?")
                terminal.send("\x1b")
                self.settled(terminal, lambda: "Excluir mensagem?" not in self.screen(terminal))
                self.assertIn("Editando mensagem", self.screen(terminal))
                terminal.send("\x1b")
                self.wait(terminal, "Respondendo a")
                self.assertIn("Reply draft", self.editor_text(terminal))
                self.assertIn("Mensagem 0001", self.screen(terminal))
                self.assertEqual(server.mutation_calls, [])
            finally:
                self.assertTrue(terminal.close())

    def test_confirming_an_empty_edit_deletes_the_message_and_restores_the_draft(self):
        with InteractionMock(count=1) as server:
            target = self.own(server)
            server.mutation_broadcast = False
            terminal = self.open(server)
            try:
                terminal.send("Preserved draft")
                self.edit_from_menu(terminal, "Mensagem 0001")
                terminal.send("\x03")
                self.wait(terminal, "Novo texto da mensagem")
                terminal.send("\n")
                self.wait(terminal, "Excluir mensagem?")
                terminal.send("\x1bOB\n")
                self.settled(terminal, lambda: "Mensagem 0001" not in self.screen(terminal))
                self.assertNotIn("Editando mensagem", self.screen(terminal))
                self.assertEqual(server.mutation_calls, [("DELETE", target["id"], None)])
                self.assertIn("Preserved draft", self.editor_text(terminal))
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(terminal.close())

    def test_edit_shows_at_once_and_returns_to_the_draft_before_the_server_answers(self):
        with InteractionMock(count=1) as server:
            self.own(server)
            server.mutation_delay = 0.8
            terminal = self.open(server)
            try:
                terminal.send("Kept draft")
                self.edit_from_menu(terminal, "Mensagem 0001")
                terminal.send("\x03Submitted edit\n")
                self.settled(terminal, lambda: len(server.mutation_calls) == 1)
                # The server is still sleeping: the history already shows the
                # text with its tag, and the editor is back on the draft.
                self.wait(terminal, "editando")
                screen = self.screen(terminal)
                self.assertIn("Submitted edit", screen)
                self.assertNotIn("Mensagem 0001", screen)
                self.assertNotIn("Editando mensagem", screen)
                self.assertNotIn("Mensagem editada", screen)
                terminal.send(" more")
                self.wait(terminal, "Mensagem editada")
                self.settled(terminal, lambda: "editando" not in self.screen(terminal))
                self.assertIn("editado", self.screen(terminal))
                self.assertIn("Submitted edit", self.screen(terminal))
                self.assertIn("Kept draft more", self.editor_text(terminal))
                self.assertEqual(len(server.mutation_calls), 1)
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(terminal.close())

    def test_failed_edit_shows_the_server_text_and_keeps_the_typed_one_for_later(self):
        with InteractionMock(count=1) as server:
            self.own(server)
            server.mutation_status = 403
            terminal = self.open(server)
            try:
                terminal.send("Kept draft")
                self.edit_from_menu(terminal, "Mensagem 0001")
                terminal.send("\x03Rejected edit\n")
                self.wait(terminal, "Sem permissão")
                self.wait(terminal, "Edição não salva")
                self.settled(terminal, lambda: "Mensagem 0001" in self.screen(terminal))
                self.assertNotIn("Rejected edit", self.screen(terminal))
                self.assertNotIn("editando", self.screen(terminal))
                # A draft in progress is never replaced by the failed edit.
                self.assertNotIn("Editando mensagem", self.screen(terminal))
                self.assertIn("Kept draft", self.editor_text(terminal))
                self.edit_from_menu(terminal, "Mensagem 0001")
                self.assertIn("Rejected edit", self.editor_text(terminal))
                terminal.send("\x1b")
                self.assertIn("Kept draft", self.editor_text(terminal))
                terminal.read(0.4)
                self.assertEqual(len(server.mutation_calls), 1)
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(terminal.close())

    def test_uncertain_edit_reconciles_history_without_replaying(self):
        with InteractionMock(count=1) as server:
            target = self.own(server)
            server.mutation_malformed = True
            server.mutation_broadcast = False
            terminal = self.open(server)
            try:
                self.edit_from_menu(terminal, "Mensagem 0001")
                terminal.send("\x03Applied but unconfirmed\n")
                self.wait(terminal, "Alteração sem confirmação")
                self.assertIn("Applied but unconfirmed", self.editor_text(terminal))
                self.settled(
                    terminal, lambda: self.screen(terminal).count("Applied but unconfirmed") >= 2
                )
                terminal.send("\x1b")
                terminal.read(0.3)
                self.assertEqual(len(server.mutation_calls), 1)
                self.assertEqual(target["content"], "Applied but unconfirmed")
            finally:
                self.assertTrue(terminal.close())

    def test_copy_text_copies_the_content_with_mentions_as_shown(self):
        with InteractionMock(count=1) as server:
            server.messages[0]["content"] = f"Oi @mention(<@{uuid(21)}>), veja\nisto aqui"
            terminal = self.open(server)
            try:
                self.wait(terminal, "isto aqui")
                shown = next(line for line in terminal.screen.display if "Oi @" in line)
                name = shown[shown.index("Oi @") + 4 : shown.index(", veja")]
                copies = len(re.findall(rb"\x1b]52;c;([^\x07]*)\x07", terminal.output))
                self.right_click(terminal, "isto aqui")
                self.wait(terminal, "Copiar texto")
                self.click(terminal, "Copiar texto")
                self.settled(
                    terminal,
                    lambda: len(re.findall(rb"\x1b]52;c;([^\x07]*)\x07", terminal.output)) > copies,
                )
                payload = re.findall(rb"\x1b]52;c;([^\x07]*)\x07", terminal.output)[-1]
                # The whole content, its own line break, and the name the history shows.
                self.assertEqual(base64.b64decode(payload).decode(), f"Oi @{name}, veja\nisto aqui")
                self.assertNotIn("Copiar texto", self.screen(terminal))
            finally:
                self.assertTrue(terminal.close())

    def opener(self, script=None):
        """PATH holding only a stand-in xdg-open, so no suite opens a real browser.

        The stand-in records its arguments, one per line, and writes to both
        of its outputs. Without a script the folder is empty: no opener exists.
        """
        folder = tempfile.TemporaryDirectory(prefix="papo-opener-")
        self.addCleanup(folder.cleanup)
        record = Path(folder.name, "opened")
        if script is not None:
            path = Path(folder.name, "xdg-open")
            path.write_text(script.format(record=record), encoding="utf-8")
            path.chmod(0o755)
        return {"PATH": folder.name}, record

    RECORDING_OPENER = (
        "#!/bin/sh\n"
        "echo SAIDA-DO-NAVEGADOR\n"
        "echo ERRO-DO-NAVEGADOR >&2\n"
        "printf '%s\\n' \"$@\" > '{record}'\n"
    )

    def test_open_in_browser_hands_a_link_only_message_to_the_system_opener(self):
        # A text fragment: ':', '~', '%' and ',' after the '#'.
        url = (
            "https://windowsforum.com/news/alleged-gta-6-xbox-executable-leak-no-playable-"
            "windows-port-and-malware-risks.453778/#:~:text=Rather%20than%20relying%20solely"
            "%20on%20slow%2C%20traditional,translates%20RDNA%202%20shaders%20to%20Vulkan%20SPIR-V"
        )
        environment, record = self.opener(self.RECORDING_OPENER)
        with InteractionMock(count=1) as server:
            server.messages[0]["content"] = f"  {url}\n"
            terminal = self.open(server, environment=environment)
            try:
                # The history shows the whole address as a link, fragment included.
                self.wait(terminal, "SPIR-V")
                for part in ("windowsforum.com", "#:~:text=", "SPIR-V"):
                    row = next(i for i, x in enumerate(terminal.screen.display) if part in x)
                    column = terminal.screen.display[row].index(part)
                    cells = terminal.screen.buffer[row]
                    self.assertTrue(
                        all(cells[column + i].underscore for i in range(len(part))), part
                    )
                written = len(terminal.output)
                self.right_click(terminal, "windowsforum.com")
                self.wait(terminal, "Abrir no navegador")
                terminal.read(0.3)
                # Under the menu the link is not a hyperlink: only the cells
                # that still show it are written as one.
                beside = hyperlink_runs(terminal.output[written:])
                self.assertTrue(beside)
                # A redraw writes its runs from the top down. One that came
                # before the selection framed the message wrote the link a row
                # higher than it ends up: the screen shows the last redraw.
                shown = []
                for run in beside:
                    self.assertEqual(run[3], url)
                    self.assertIn(run[4], url)
                    if shown and run[:2] <= shown[-1][:2]:
                        shown = []
                    shown.append(run)
                for row, column, _, address, text in shown:
                    self.assertEqual(
                        terminal.screen.display[row][column : column + len(text)], text
                    )
                rows = terminal.screen.display

                def row_of(text):
                    return next(i for i, line in enumerate(rows) if text in line)

                # A content option, between the profile and the copy.
                self.assertEqual(row_of("Abrir no navegador"), row_of("Ver perfil") + 1)
                self.assertEqual(row_of("Copiar texto"), row_of("Abrir no navegador") + 1)
                self.assertFalse(record.exists())
                self.click(terminal, "Abrir no navegador")
                # The whole address as one argument, and nothing else.
                self.settled(
                    terminal,
                    lambda: record.exists() and record.read_text(encoding="utf-8") == url + "\n",
                )
                self.wait(terminal, "Link aberto no navegador.")
                self.assertNotIn("Abrir no navegador", self.screen(terminal))
                # What the opener prints never reaches the terminal.
                terminal.read(0.3)
                self.assertNotIn(b"-DO-NAVEGADOR", bytes(terminal.output))
            finally:
                self.assertTrue(terminal.close())

    def test_open_in_browser_is_offered_only_when_the_text_is_a_single_link(self):
        environment, record = self.opener(self.RECORDING_OPENER)
        for content in (
            "veja https://example.com/a",
            "https://example.com/a https://example.com/b",
            "ftp://example.com/a",
        ):
            with self.subTest(content=content), InteractionMock(count=1) as server:
                server.messages[0]["content"] = content
                terminal = self.open(server, environment=environment)
                try:
                    self.right_click(terminal, "example.com/a")
                    self.wait(terminal, "Copiar texto")
                    self.assertNotIn("Abrir no navegador", self.screen(terminal))
                finally:
                    self.assertTrue(terminal.close())
        self.assertFalse(record.exists())

    def test_open_in_browser_reports_a_missing_system_opener(self):
        environment, record = self.opener()
        with InteractionMock(count=1) as server:
            server.messages[0]["content"] = "<https://example.com/a?b=c>"
            terminal = self.open(server, environment=environment)
            try:
                self.right_click(terminal, "example.com/a")
                self.click(terminal, "Abrir no navegador")
                self.wait(terminal, "Falha ao abrir o navegador.")
                self.assertNotIn("Abrir no navegador", self.screen(terminal))
                self.assertFalse(record.exists())
            finally:
                self.assertTrue(terminal.close())

    def test_copy_text_is_not_offered_without_text(self):
        with InteractionMock(count=1) as server:
            server.messages[0]["content"] = "   "
            server.messages[0]["attachments"] = [
                {
                    "id": uuid(901),
                    "mime_type": "text/plain",
                    "original_file_name": "nota.txt",
                    "size_bytes": 4,
                    "moderation_status": "clean",
                }
            ]
            terminal = self.open(server)
            try:
                self.right_click(terminal, "nota.txt")
                self.wait(terminal, "Ver perfil")
                self.assertNotIn("Copiar texto", self.screen(terminal))
            finally:
                self.assertTrue(terminal.close())

    def test_menu_groups_are_separated_by_lines_that_clicks_skip(self):
        with InteractionMock(count=1) as server:
            self.own(server)
            terminal = self.open(server)
            try:
                self.right_click(terminal, "Mensagem 0001")
                self.wait(terminal, "Excluir mensagem")
                rows = terminal.screen.display

                def row_of(text):
                    return next(i for i, line in enumerate(rows) if text in line)

                def is_line(i):
                    # The line-drawing glyph is "q" in the POSIX observer.
                    return "qqqqqqqq" in rows[i] or "────────" in rows[i]

                reactors, reaction = row_of("Ver quem reagiu"), row_of("Adicionar reação")
                reply, profile = row_of("Responder"), row_of("Ver perfil")
                copy = row_of("Copiar texto")
                edit, delete = row_of("Editar mensagem"), row_of("Excluir mensagem")
                self.assertEqual(reaction, reactors + 1)  # Same group: no line.
                self.assertTrue(is_line(reaction + 1) and reply == reaction + 2)
                self.assertTrue(is_line(reply + 1))  # Navigation | content.
                self.assertEqual(copy, profile + 1)  # Copying is content too.
                self.assertTrue(is_line(copy + 1) and edit == copy + 2)  # Content | own.
                self.assertEqual(delete, edit + 1)
                column = rows[delete].index("Excluir mensagem") + 1
                terminal.click(reaction + 1, column)  # A divider is not an option.
                terminal.read(0.3)
                self.assertIn("Excluir mensagem", self.screen(terminal))
                self.assertNotIn("Excluir mensagem?", self.screen(terminal))
                self.assertEqual(server.mutation_calls, [])
                terminal.click(delete, column)
                self.wait(terminal, "Excluir mensagem?")
            finally:
                self.assertTrue(terminal.close())

    def test_delete_confirmation_escape_default_cancel_and_success(self):
        with InteractionMock(count=1) as server:
            target = self.own(server)
            server.mutation_broadcast = False
            terminal = self.open(server)
            try:
                terminal.send("Preserved draft\ue00am")
                self.wait(terminal, "Excluir mensagem")
                terminal.send("\x1bOB" * 7 + "\n")  # Excluir is the last item.
                self.wait(terminal, "Excluir mensagem?")
                terminal.send("\n")  # Cancel is selected initially.
                self.assertEqual(server.mutation_calls, [])
                self.right_click(terminal, "Mensagem 0001")
                self.click(terminal, "Excluir mensagem")
                self.wait(terminal, "Excluir mensagem?")
                terminal.send("\x1b")
                self.assertEqual(server.mutation_calls, [])
                self.confirm_delete(terminal, "Mensagem 0001")
                self.settled(terminal, lambda: "Mensagem 0001" not in self.screen(terminal))
                self.assertEqual(server.mutation_calls, [("DELETE", target["id"], None)])
                self.assertIn("Preserved draft", self.editor_text(terminal))
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(terminal.close())

    def test_mouse_confirms_deletion_and_x_cancels_edit(self):
        with InteractionMock(count=1) as server:
            self.own(server)
            terminal = self.open(server)
            try:
                terminal.send("Preserved draft")
                self.edit_from_menu(terminal, "Mensagem 0001")
                self.click(terminal, "[x]")
                self.assertNotIn("Editando mensagem", self.screen(terminal))
                self.assertIn("Preserved draft", self.editor_text(terminal))
                self.right_click(terminal, "Mensagem 0001")
                self.click(terminal, "Excluir mensagem")
                self.wait(terminal, "Excluir mensagem?")
                for row, line in enumerate(terminal.screen.display):
                    if "Excluir mensagem" in line and "?" not in line:
                        terminal.click(row, line.index("Excluir mensagem") + 2)
                        break
                else:
                    self.fail("Missing delete confirmation")
                self.settled(terminal, lambda: "Mensagem 0001" not in self.screen(terminal))
                self.assertEqual(len(server.mutation_calls), 1)
                self.assertEqual(server.mutation_calls[0][0], "DELETE")
            finally:
                self.assertTrue(terminal.close())

    def test_delete_errors_keep_message_and_do_not_repeat(self):
        for code in (403, 429, 500):
            with self.subTest(code=code), InteractionMock(count=1) as server:
                server.mutation_status = code
                terminal = self.open(server)
                try:
                    self.confirm_delete(terminal, "Mensagem 0001")
                    self.wait(
                        terminal,
                        "Sem permissão"
                        if code == 403
                        else "Limite de requisições"
                        if code == 429
                        else "Alteração sem confirmação",
                    )
                    terminal.read(0.4)
                    self.assertIn("Mensagem 0001", self.screen(terminal))
                    self.assertEqual(len(server.mutation_calls), 1)
                finally:
                    self.assertTrue(terminal.close())

    def test_remote_delete_and_404_cancel_edit_without_sending_a_new_message(self):
        for remote in (False, True):
            with self.subTest(remote=remote), InteractionMock(count=1) as server:
                target = self.own(server)
                terminal = self.open(server)
                try:
                    terminal.send("Preserved draft")
                    self.edit_from_menu(terminal, "Mensagem 0001")
                    if remote:
                        self.settled(terminal, lambda: bool(server.peers))
                        server.messages.clear()
                        server.emit(
                            dict(type="message_delete", id=target["id"], channel_id=CHANNEL)
                        )
                    else:
                        server.mutation_status = 404
                        terminal.send(" changed\n")
                    self.settled(terminal, lambda: "Editando mensagem" not in self.screen(terminal))
                    self.assertIn("Preserved draft", self.editor_text(terminal))
                    self.assertEqual(server.message_count, 0)
                    # The refused edit leaves the editor as its request is sent, before it arrives.
                    expected = 0 if remote else 1
                    self.settled(terminal, lambda: len(server.mutation_calls) >= expected)
                    self.assertEqual(len(server.mutation_calls), expected)
                finally:
                    self.assertTrue(terminal.close())

    def test_channel_change_during_edit_request_preserves_other_conversation(self):
        with InteractionMock(count=1) as server:
            self.own(server)
            server.mutation_delay = 0.6
            # Without the realtime echo, only the answer can refresh the window
            # of the channel left meanwhile.
            server.mutation_broadcast = False
            terminal = self.open(server)
            try:
                self.edit_from_menu(terminal, "Mensagem 0001")
                terminal.send("\x03Edited in geral\n")
                self.settled(terminal, lambda: len(server.mutation_calls) == 1)
                terminal.send("\x1b\x1b\x1bOB\nOther draft")
                self.wait(terminal, "# outro · Histórico")
                self.wait(terminal, "Mensagem editada")
                self.assertIn("Other draft", self.editor_text(terminal))
                self.assertNotIn("Edited in geral", self.screen(terminal))
                self.assertNotIn("Editando mensagem", self.screen(terminal))
                terminal.send("\x1b\x1b\x1bOA\n")
                self.wait(terminal, "# geral · Histórico")
                self.wait(terminal, "Edited in geral")
                self.assertNotIn("editando", self.screen(terminal))
                self.assertEqual(len(server.mutation_calls), 1)
            finally:
                self.assertTrue(terminal.close())


if __name__ == "__main__":
    test_main(
        1,
    )
