"""Message selection, replies and reactions through the actual TUI.

Reaction fixtures use distinct BMP glyphs, which fit ncurses' Windows wchar_t.
The native input suites separately verify non-BMP input and message payloads.
"""

from test_context import main as test_main

import re
from history_mock import CHANNEL, OTHER, uuid
from interaction_mock import InteractionMock


import terminal_interactions as support


class MessageInteractions(support.MessageInteractions):
    def test_f7_selects_messages_and_context_menu_is_available_directly(self):
        with InteractionMock() as server:
            terminal = self.open(server)
            try:
                self.resize(terminal, 32, 100)
                self.wait(terminal, "Mensagem 0003")
                terminal.send("Draft\ue00a")
                self.wait(terminal, "Foco: Seleção")
                self.assertNotIn("Escolha uma mídia", self.screen(terminal))
                self.assertNotIn("Nenhuma mídia", self.screen(terminal))
                terminal.send("\n")
                self.assertNotIn("Ver quem reagiu", self.screen(terminal))
                self.assertIn("Foco: Seleção", self.screen(terminal))
                self.assertEqual(server.message_count, 0)
                terminal.send("\x1bOAm")
                self.wait(terminal, "Ver quem reagiu")
                self.wait(terminal, "Adicionar reação")
                terminal.send("m")
                self.settled(terminal, lambda: "Ver quem reagiu" not in self.screen(terminal))
                self.assertNotIn("Ver quem reagiu", self.screen(terminal))
                self.assertIn("Foco: Seleção", self.screen(terminal))
                terminal.send("m")
                self.wait(terminal, "Ver quem reagiu")
                terminal.send("\x1b\x1b")
                self.settled(terminal, lambda: "Ver quem reagiu" not in self.screen(terminal))
                self.right_click(terminal, "Mensagem 0001")
                self.wait(terminal, "Responder")
                self.click(terminal, "Responder")
                self.wait(terminal, "Respondendo a")
                self.assertIn("Draft", self.editor_text(terminal))
                terminal.send("\n")
                self.wait(terminal, "Mensagem confirmada")
                request = next(
                    r for r in server.requests if r[0] == "POST" and r[1].endswith("/messages")
                )
                self.assertEqual(request[3]["reply_to"], server.messages[0]["id"])
                self.assertEqual(server.sent_messages[0]["reply_to"], server.messages[0]["id"])
                self.assertNotIn("Respondendo a", self.screen(terminal))
                self.assertNotIn(b"Synthetic!123", terminal.output)
            finally:
                self.assertTrue(terminal.close())

    def test_keyboard_menu_stays_next_to_selected_message_after_scroll_and_resize(self):
        with InteractionMock(count=60) as server:
            terminal = self.open(server)
            try:
                self.resize(terminal, 32, 100)
                self.wait(terminal, "Mensagem 0060")
                terminal.send("Preserved draft\ue00am")

                def check_position(message):
                    # The message row stays within the menu's frame, from the
                    # border above its first item to the one below its last.
                    def rows_of(rows):
                        def find(text):
                            return next((i for i, line in enumerate(rows) if text in line), None)

                        return find(message), find("Ver quem reagiu"), find("Excluir mensagem")

                    def positioned():
                        rows = terminal.screen.display
                        message_row, menu_row, last_row = rows_of(rows)
                        return (
                            None not in (message_row, menu_row, last_row)
                            and menu_row - 1 <= message_row <= last_row + 1
                            and rows[menu_row].index("Ver quem reagiu")
                            > rows[message_row].index(message) + len(message)
                        )

                    self.settled(terminal, positioned)
                    rows = terminal.screen.display
                    message_row, menu_row, last_row = rows_of(rows)
                    self.assertLessEqual(menu_row - 1, message_row, self.screen(terminal))
                    self.assertLessEqual(message_row, last_row + 1, self.screen(terminal))
                    self.assertGreater(
                        rows[menu_row].index("Ver quem reagiu"),
                        rows[message_row].index(message) + len(message),
                        self.screen(terminal),
                    )

                check_position("Mensagem 0060")
                terminal.send("\x1b")
                self.settled(terminal, lambda: "Ver quem reagiu" not in self.screen(terminal))
                terminal.send("\x1bOA" * 24 + "m")
                check_position("Mensagem 0036")
                self.resize(terminal, 24, 60)
                check_position("Mensagem 0036")
                terminal.send("m")
                self.settled(terminal, lambda: "Ver quem reagiu" not in self.screen(terminal))
                self.assertNotIn("Ver quem reagiu", self.screen(terminal))
                terminal.send("\x1b")
                self.assertIn("Preserved draft", self.editor_text(terminal))
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(terminal.close())

    def test_manual_retry_keeps_captured_reply_and_preserves_new_target(self):
        with InteractionMock(count=2) as server:
            server.scenario = "send-forbidden"
            terminal = self.open(server)
            try:
                self.resize(terminal, 32, 140)
                self.right_click(terminal, "Mensagem 0001")
                self.click(terminal, "Responder")
                terminal.send("Reply to first message\n")
                self.wait(terminal, "Sem permissão")
                self.right_click(terminal, "Mensagem 0002")
                self.click(terminal, "Responder")
                server.scenario = "public"
                terminal.send("\x19")
                self.wait(terminal, "Mensagem confirmada")
                self.assertEqual(server.sent_messages[0]["reply_to"], server.messages[0]["id"])
                reply_strip = next(
                    line for line in terminal.screen.display if "Respondendo a" in line
                )
                self.assertIn("Mensagem 0002", reply_strip)
                requests = [
                    r for r in server.requests if r[0] == "POST" and r[1].endswith("/messages")
                ]
                self.assertEqual(
                    [r[3]["reply_to"] for r in requests], [server.messages[0]["id"]] * 2
                )
            finally:
                self.assertTrue(terminal.close())

    def test_reply_shortcut_focuses_editor_and_captures_selected_message(self):
        with InteractionMock(count=2) as server:
            terminal = self.open(server)
            try:
                self.resize(terminal, 32, 100)
                self.wait(terminal, "Mensagem 0002")
                terminal.send("Preserved draft\ue00a\x1bOAR")
                self.wait(terminal, "Respondendo a")
                self.wait(terminal, "Foco: Mensagem")
                self.assertIn(
                    "Mensagem 0001",
                    next(line for line in terminal.screen.display if "Respondendo a" in line),
                )
                self.assertIn("Preserved draft", self.editor_text(terminal))
                terminal.send("\n")
                self.wait(terminal, "Mensagem confirmada")
                self.assertEqual(server.sent_messages[0]["reply_to"], server.messages[0]["id"])
                self.assertEqual(server.sent_messages[0]["content"], "Preserved draft")
            finally:
                self.assertTrue(terminal.close())

    def test_end_moves_selection_to_newest_message_without_reloading(self):
        with InteractionMock(count=60) as server:
            terminal = self.open(server)
            try:
                self.resize(terminal, 32, 100)
                self.wait(terminal, "Mensagem 0060")
                terminal.send("" + "\x1bOA" * 30)
                self.wait(terminal, "Mensagem 0030")
                self.settled(terminal, lambda: "Mensagem 0060" not in self.screen(terminal))
                reads = [r for r in server.requests if r[0] == "GET" and "/messages" in r[1]]
                terminal.send("\x1bOF")
                self.wait(terminal, "Mensagem 0060")
                terminal.send("R")
                self.wait(terminal, "Respondendo a")
                self.assertIn(
                    "Mensagem 0060",
                    next(line for line in terminal.screen.display if "Respondendo a" in line),
                )
                # The loaded window already ends at the newest message.
                self.assertEqual(
                    [r for r in server.requests if r[0] == "GET" and "/messages" in r[1]], reads
                )
            finally:
                self.assertTrue(terminal.close())

    def test_escape_cancels_reply_and_highlight_without_leaving_editor_or_losing_text(self):
        with InteractionMock(count=2) as server:
            terminal = self.open(server)
            try:
                self.resize(terminal, 32, 100)
                self.wait(terminal, "Mensagem 0002")
                terminal.send("Preserved draft\ue00a\x1bOAr")
                self.wait(terminal, "Respondendo a")
                border = next(
                    i
                    for i, line in enumerate(terminal.screen.display)
                    if "↰ Respondendo" in line and "Respondendo a" not in line
                )
                original = next(
                    i
                    for i, line in enumerate(terminal.screen.display)
                    if "Mensagem 0001" in line and "Respondendo a" not in line
                )
                self.assertLess(border, original)
                self.assertLessEqual(original - border, 2)
                self.wait(terminal, "Foco: Mensagem")
                terminal.send("\x1b")
                self.settled(terminal, lambda: "Respondendo" not in self.screen(terminal))
                self.assertNotIn("Respondendo", self.screen(terminal))
                self.assertIn("Foco: Mensagem", self.screen(terminal))
                self.assertIn("Preserved draft", self.editor_text(terminal))
                terminal.send("\n")
                self.wait(terminal, "Mensagem confirmada")
                self.assertEqual(server.sent_messages[0]["content"], "Preserved draft")
                self.assertIsNone(server.sent_messages[0].get("reply_to"))
                request = next(
                    r for r in server.requests if r[0] == "POST" and r[1].endswith("/messages")
                )
                self.assertNotIn("reply_to", request[3])
            finally:
                self.assertTrue(terminal.close())

    def test_context_menu_does_not_edit_or_send_the_draft_on_paste(self):
        with InteractionMock(count=1) as server:
            terminal = self.open(server)
            try:
                terminal.send("Preserved draft")
                self.right_click(terminal, "Mensagem 0001")
                terminal.send("\x1b[200~Injected paste\nnot a send\x1b[201~")
                self.wait(terminal, "Responder")
                terminal.send("\x1b")
                self.settled(terminal, lambda: "Responder" not in self.screen(terminal))
                self.assertIn("Preserved draft", self.editor_text(terminal))
                self.assertNotIn("Injected", self.editor_text(terminal))
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(terminal.close())

    def test_quote_uses_webhook_author_and_jumps_to_original(self):
        with InteractionMock() as server:
            original = server.messages[0]
            original.update(
                author_id=None,
                webhook_id=uuid(700),
                external_author={"name": "Build Bot"},
                content="Original do webhook",
            )
            server.messages[-1]["reply_to"] = original["id"]
            terminal = self.open(server)
            try:
                self.resize(terminal, 32, 100)
                self.wait(terminal, "↰ Build Bot: Original do webhook")
                self.assertNotIn("Resposta:", self.screen(terminal))
                self.click(terminal, "↰ Build Bot:")
                self.wait(terminal, "Foco: Seleção")
                self.assertIn("Original do webhook", self.screen(terminal))
                server.emit(
                    dict(
                        type="message_edit",
                        id=original["id"],
                        channel_id=CHANNEL,
                        content="Original editada",
                        edited_at="2026-10-13T00:00:00Z",
                    )
                )
                self.wait(terminal, "↰ Build Bot: Original editada")
                server.emit(dict(type="message_delete", id=original["id"], channel_id=CHANNEL))
                self.wait(terminal, "↰ mensagem não disponível")
            finally:
                self.assertTrue(terminal.close())

    def test_old_original_is_resolved_automatically_without_scrolling(self):
        with InteractionMock(count=320) as server:
            server.messages[0]["content"] = "Original muito antiga"
            # Written by someone with no message in the loaded window.
            server.messages[0]["author_id"] = uuid(29)
            server.messages[-1]["reply_to"] = server.messages[0]["id"]
            terminal = self.open(server)
            try:
                self.wait(terminal, "Mensagem 0320")
                self.wait(terminal, f"↰ Autor {uuid(29)[-1]}: Original muito antiga")
                self.assertIn("Mensagem 0320", self.screen(terminal))
                pages = [r for r in server.requests if r[0] == "GET" and "last_id=" in r[1]]
                self.assertGreaterEqual(len(pages), 3)
                self.assertFalse(any(OTHER in r[1] for r in pages))
                self.click(terminal, "Original muito antiga")
                self.wait(terminal, "Foco: Seleção")
                self.settled(terminal, lambda: "Mensagem 0320" not in self.screen(terminal))
                self.assertIn("Original muito antiga", self.screen(terminal))
                self.resize(terminal, 20, 60)
                self.assertIn("Original muito antiga", self.screen(terminal))
            finally:
                self.assertTrue(terminal.close())

    def test_quote_lookup_failure_does_not_claim_original_was_deleted(self):
        with InteractionMock(count=220) as server:
            server.messages[-1]["reply_to"] = server.messages[0]["id"]
            server.lookup_status = 503
            terminal = self.open(server)
            try:
                self.wait(terminal, "Falha ao buscar")
                self.assertNotIn("↰ mensagem não disponível", self.screen(terminal))
                count = len([r for r in server.requests if "last_id=" in r[1]])
                terminal.read(0.4)
                self.assertEqual(count, len([r for r in server.requests if "last_id=" in r[1]]))
            finally:
                self.assertTrue(terminal.close())

    def test_failed_jump_retries_in_place_without_automatic_requests(self):
        with InteractionMock(count=220) as server:
            server.messages[0]["content"] = "Original to revisit"
            server.messages[-1]["reply_to"] = server.messages[0]["id"]
            terminal = self.open(server)
            try:
                self.wait(terminal, "Original to revisit")
                server.lookup_status = 503
                self.click(terminal, "Original to revisit")
                self.wait(terminal, "Falha ao carregar")
                count = len([r for r in server.requests if "last_id=" in r[1]])
                terminal.read(0.4)
                self.assertEqual(count, len([r for r in server.requests if "last_id=" in r[1]]))
                self.assertIn("Mensagem 0220", self.screen(terminal))
                server.lookup_status = None
                terminal.send("\x12")
                self.wait(terminal, "Foco: Seleção")
                self.assertIn("Original to revisit", self.screen(terminal))
                self.assertNotIn("Mensagem 0220", self.screen(terminal))
            finally:
                self.assertTrue(terminal.close())

    def test_click_toggles_own_reaction_without_double_counting_ws(self):
        with InteractionMock(count=1) as server:
            message = server.messages[0]["id"]
            server.seed(message, {"unicode": "☕"}, [uuid(30), uuid(31)])
            terminal = self.open(server)
            try:
                self.wait(terminal, "[☕ 2]")
                terminal.send("Unsaved draft")
                self.wait(terminal, "Unsaved draft")
                self.click(terminal, "[☕ 2]")
                self.wait(terminal, "[☕ 3]")
                self.settled(terminal, lambda: len(server.reaction_calls) == 1)
                # A reaction reloads the history, and a new one is refused until that ends: wait
                # for the reload's read to reach the server, then for the end of its notice, which
                # the history clears once the reload has replaced it.
                reacted = next(
                    i
                    for i, r in enumerate(server.requests)
                    if r[0] == "POST" and "/reactions" in r[1]
                )
                self.settled(
                    terminal,
                    lambda: any(
                        r[0] == "GET" and r[1].split("?")[0].endswith("/messages")
                        for r in server.requests[reacted:]
                    ),
                    seconds=8,
                )
                self.settled(
                    terminal, lambda: "Recuperando canais" not in self.screen(terminal), seconds=8
                )
                self.click(terminal, "[☕ 3]")
                self.wait(terminal, "[☕ 2]")
                self.settled(terminal, lambda: len(server.reaction_calls) == 2)
                self.assertEqual([r[0] for r in server.reaction_calls], ["POST", "DELETE"])
                self.assertIn("Unsaved draft", self.editor_text(terminal))
            finally:
                self.assertTrue(terminal.close())

    def test_reaction_picker_does_not_insert_into_draft(self):
        with InteractionMock(count=1) as server:
            terminal = self.open(server)
            try:
                terminal.send("Preserved draft")
                self.wait(terminal, "Mensagem 0001")
                terminal.send("\ue00ae")
                self.wait(terminal, "Reagir · Esc voltar")
                self.wait(terminal, "Unicode")
                terminal.send("grinning\x1bOB\x1bOB\n")
                self.settled(terminal, lambda: len(server.reaction_calls) == 1)
                self.settled(terminal, lambda: "Reagir · Esc voltar" not in self.screen(terminal))
                self.assertEqual(server.reaction_calls[0][2]["unicode"], "😀")
                self.assertIn("Preserved draft", self.editor_text(terminal))
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(terminal.close())

    def test_canceling_reaction_picker_restores_ordinary_emoji_completion(self):
        with InteractionMock(count=1) as server:
            terminal = self.open(server)
            try:
                terminal.send("Preserved draft ")
                self.right_click(terminal, "Mensagem 0001")
                self.click(terminal, "Adicionar reação")
                self.wait(terminal, "Unicode")
                terminal.send("\x1b")
                self.settled(terminal, lambda: "Reagir · Esc voltar" not in self.screen(terminal))
                terminal.send(":grinning")
                self.settled(terminal, lambda: ":grinning" in self.editor_text(terminal))
                terminal.send("\t")
                # Tab and the completed editor frame can arrive after send's
                # short read, especially in the sanitizer build under load.
                self.settled(terminal, lambda: ":grinning" not in self.editor_text(terminal))
                self.assertEqual(server.reaction_calls, [])
                self.assertEqual(server.message_count, 0)
                self.assertIn("Preserved draft", self.editor_text(terminal))
                self.assertNotIn(":grinning", self.editor_text(terminal))
                terminal.send("\n")
                self.settled(terminal, lambda: server.message_count == 1)
                self.assertEqual(server.sent_messages[0]["content"], "Preserved draft 😀")
                self.assertEqual(server.reaction_calls, [])
            finally:
                self.assertTrue(terminal.close())

    def test_reaction_429_is_not_replayed(self):
        with InteractionMock(count=1) as server:
            server.seed(server.messages[0]["id"], {"unicode": "☕"}, [uuid(30)])
            server.reaction_status = 429
            terminal = self.open(server)
            try:
                self.wait(terminal, "[☕ 1]")
                self.click(terminal, "[☕ 1]")
                self.settled(terminal, lambda: len(server.reaction_calls) == 1)
                terminal.read(1.2)
                self.assertEqual(len(server.reaction_calls), 1)
                self.assertIn("[☕ 1]", self.screen(terminal))
            finally:
                self.assertTrue(terminal.close())

    def test_inflight_reaction_does_not_apply_to_another_channel(self):
        with InteractionMock(count=1) as server:
            server.seed(server.messages[0]["id"], {"unicode": "☕"}, [uuid(30)])
            server.reaction_delay = 0.7
            terminal = self.open(server)
            try:
                self.wait(terminal, "[☕ 1]")
                self.click(terminal, "[☕ 1]")
                self.settled(terminal, lambda: len(server.reaction_calls) == 1)
                terminal.send("\x1b\x1bOB\n")
                self.wait(terminal, "Conteúdo do outro canal")
                self.assertNotIn("[☕", self.screen(terminal))
                self.assertEqual(len(server.reaction_calls), 1)
                terminal.send("\x1b\x1bOA\n")
                self.wait(terminal, "[☕ 2]")
            finally:
                self.assertTrue(terminal.close())

    def test_reaction_failures_preserve_counts_without_retries(self):
        for status in (400, 403, 404, 409, 500):
            with self.subTest(status=status), InteractionMock(count=1) as server:
                server.seed(server.messages[0]["id"], {"unicode": "☕"}, [uuid(30)])
                server.reaction_status = status
                terminal = self.open(server)
                try:
                    self.wait(terminal, "[☕ 1]")
                    self.click(terminal, "[☕ 1]")
                    self.settled(terminal, lambda: len(server.reaction_calls) == 1)
                    terminal.read(0.2)
                    self.assertIn("[☕ 1]", self.screen(terminal))
                    self.assertEqual(len(server.reaction_calls), 1)
                finally:
                    self.assertTrue(terminal.close())

    def test_participants_load_multiple_groups_and_pages(self):
        with InteractionMock(count=1) as server:
            message = server.messages[0]["id"]
            for i in range(103):
                server.seed(message, {"unicode": "☕" if i % 2 else "☀"}, [uuid(30 + i)])
            terminal = self.open(server)
            try:
                self.wait(terminal, "Mensagem 0001")
                terminal.send("\ue00aE")
                self.wait(terminal, "Quem reagiu")
                self.wait(terminal, "Autor")
                terminal.send("\x1bOC" + "\x1b[6~" * 14)
                self.wait(terminal, "Fim da lista")
                pages = [r for r in server.requests if r[0] == "GET" and "/reactions?" in r[1]]
                self.assertEqual(len(pages), 2)
                self.assertIn("last_id=", pages[1][1])
                terminal.send("\x1b")
                self.settled(terminal, lambda: "Quem reagiu" not in self.screen(terminal))
                self.assertNotIn("Quem reagiu", self.screen(terminal))
            finally:
                self.assertTrue(terminal.close())

    def test_participant_columns_select_filter_and_scroll_independently(self):
        with InteractionMock(count=1) as server:
            emojis = [
                "☀",
                "☕",
                "♥",
                "⚡",
                "❄",
                "☃",
                "♠",
                "♣",
                "♦",
                "♨",
                "⚽",
                "⛳",
                "✅",
                "❌",
                "⭐",
                "⌚",
                "⌛",
                "☎",
                "⚓",
                "☂",
            ]
            message = server.messages[0]["id"]
            server.seed(message, {"unicode": emojis[0]}, [uuid(300 + i) for i in range(35)])
            for i, emoji in enumerate(emojis[1:], 1):
                server.seed(message, {"unicode": emoji}, [uuid(400 + i)])
            parent = server.route

            def route(method, path, body):
                if method == "POST" and path.endswith("/users/user_summary_batch"):
                    return 200, [
                        {"id": id, "username": f"Pessoa {int(id[-12:], 16):04d}", "nickname": None}
                        for id in body["ids"]
                    ]
                return parent(method, path, body)

            server.api_handler = route
            terminal = self.open(server)
            try:
                self.resize(terminal, 32, 100)
                self.wait(terminal, "Mensagem 0001")
                terminal.send("Preserved draft\ue00aE")
                self.wait(terminal, "Pessoa 0334")
                self.wait(terminal, "Fim da lista")

                def columns():
                    self.settled(
                        terminal,
                        lambda: (
                            any(
                                "Reações" in line and "Pessoas" in line
                                for line in terminal.screen.display
                            )
                            and "Fim da lista" in self.screen(terminal)
                        ),
                    )
                    display = terminal.screen.display
                    header = next(
                        i
                        for i, line in enumerate(display)
                        if "Reações" in line and "Pessoas" in line
                    )
                    end = next(
                        i for i in range(header, len(display)) if "Fim da lista" in display[i]
                    )
                    left, right = display[header].index("Reações"), display[header].index("Pessoas")
                    return (
                        header,
                        left,
                        right,
                        [
                            (
                                "".join(
                                    terminal.screen.buffer[row][col].data
                                    for col in range(left, right)
                                ),
                                "".join(
                                    terminal.screen.buffer[row][col].data
                                    for col in range(right, terminal.screen.columns)
                                ),
                            )
                            for row in range(header + 2, end - 1)
                        ],
                    )

                def people():
                    rows = columns()[3]
                    return [
                        match[0] for line in rows if (match := re.findall(r"Pessoa \d+", line[1]))
                    ]

                header, left, right, rows = columns()
                initial_left = [line[0] for line in rows]
                self._protocol_checkpoint = len(terminal.output)
                expected_initial = [f"Pessoa {i:04d}" for i in range(334, 334 - len(rows), -1)]
                self.settled(terminal, lambda: people() == expected_initial)
                initial_people = people()
                self.assertIn("☀ 35", "\n".join(initial_left))
                self.assertNotIn("☂", "\n".join(initial_left))
                terminal.send(f"\x1b[<65;{right + 3};{header + 4}M")
                # One wheel event moves three rows. A changed list may be an
                # intermediate ConPTY repaint; wait for the complete viewport.
                right_scrolled = [f"Pessoa {i:04d}" for i in range(331, 331 - len(rows), -1)]
                self.settled(terminal, lambda: people() == right_scrolled)
                self.assertNotEqual(right_scrolled, initial_people)
                self.settled(terminal, lambda: [line[0] for line in columns()[3]] == initial_left)
                self.assertEqual([line[0] for line in columns()[3]], initial_left)
                terminal.send("\x1bOD")
                for _ in range(3):
                    terminal.send(f"\x1b[<65;{left + 3};{header + 4}M")
                self.settled(
                    terminal,
                    lambda: (
                        "☂" in "\n".join(line[0] for line in columns()[3])
                        and people() == right_scrolled
                    ),
                )
                self.assertIn("☂", "\n".join(line[0] for line in columns()[3]))
                self.assertEqual(people(), right_scrolled)
                terminal.send("\x1bOB" * 13 + "\n")
                self.settled(terminal, lambda: people() == ["Pessoa 0419"])
                self.assertEqual(people(), ["Pessoa 0419"])
                terminal.send("\x1bOD")
                header, left, right, rows = columns()
                row = next(i for i, line in enumerate(rows) if "♠" in line[0])
                terminal.click(header + 2 + row, left + 1)
                self.settled(terminal, lambda: people() == ["Pessoa 0406"])
                self.assertEqual(people(), ["Pessoa 0406"])
                terminal.send("\x1bOC\x1bOA\x1bOD")
                self.assertEqual(people(), ["Pessoa 0406"])
                self.resize(terminal, 18, 48)
                self.wait(terminal, "Pessoa 0406")
                self.assertEqual(people(), ["Pessoa 0406"])
                terminal.send("\x1b\x1b")
                self.settled(terminal, lambda: "Quem reagiu" not in self.screen(terminal))
                self.assertIn("Preserved draft", self.editor_text(terminal))
                pages = [r for r in server.requests if r[0] == "GET" and "/reactions?" in r[1]]
                self.assertEqual(len(pages), 1)
                self.assertEqual(server.reaction_calls, [])
                self.assertEqual(server.message_count, 0)
            finally:
                self.assertTrue(terminal.close())

    def test_participant_failure_waits_for_explicit_retry(self):
        with InteractionMock(count=1) as server:
            server.seed(server.messages[0]["id"], {"unicode": "☕"}, [uuid(30)])
            server.reactor_status = 503
            terminal = self.open(server)
            try:
                self.wait(terminal, "Mensagem 0001")
                terminal.send("\ue00aE")
                self.wait(terminal, "Falha ao listar")
                terminal.read(0.4)

                def pages():
                    return [r for r in server.requests if r[0] == "GET" and "/reactions?" in r[1]]

                self.assertEqual(len(pages()), 1)
                server.reactor_status = None
                terminal.send("\x12")
                self.wait(terminal, "Autor e")
                self.wait(terminal, "Fim da lista")
                self.assertEqual(len(pages()), 2)
            finally:
                self.assertTrue(terminal.close())

    def test_older_selected_emoji_loads_missing_participant_pages_automatically(self):
        with InteractionMock(count=1) as server:
            message = server.messages[0]["id"]
            server.seed(message, {"unicode": "☀"}, [uuid(30)])
            server.seed(message, {"unicode": "☕"}, [uuid(100 + i) for i in range(120)])
            terminal = self.open(server)
            try:
                self.wait(terminal, "Mensagem 0001")
                terminal.send("\ue00aE")
                self.wait(terminal, "Autor e")
                self.wait(terminal, "Fim da lista")
                self.assertIn("☀ 1", self.screen(terminal))
                self.assertIn("☕ 120", self.screen(terminal))
                pages = [r for r in server.requests if r[0] == "GET" and "/reactions?" in r[1]]
                self.assertEqual(len(pages), 2)
                terminal.read(0.3)
                self.assertEqual(
                    len([r for r in server.requests if r[0] == "GET" and "/reactions?" in r[1]]), 2
                )
            finally:
                self.assertTrue(terminal.close())

    def test_complete_selected_group_does_not_prefetch_other_groups(self):
        with InteractionMock(count=1) as server:
            message = server.messages[0]["id"]
            server.seed(message, {"unicode": "☕"}, [uuid(100 + i) for i in range(200)])
            server.seed(message, {"unicode": "☀"}, [uuid(30)])
            terminal = self.open(server)
            try:
                self.wait(terminal, "Mensagem 0001")
                terminal.send("\ue00aE")
                self.wait(terminal, "Role para carregar mais")
                terminal.send("\x1bOB\n")
                self.wait(terminal, "Autor e")
                terminal.read(0.4)
                pages = [r for r in server.requests if r[0] == "GET" and "/reactions?" in r[1]]
                self.assertEqual(len(pages), 1)
                self.assertIn("☕ 200", self.screen(terminal))
                self.assertIn("☀ 1", self.screen(terminal))
            finally:
                self.assertTrue(terminal.close())

    def test_participant_panel_closes_when_history_recovers_after_reconnect(self):
        with InteractionMock(count=1) as server:
            server.seed(server.messages[0]["id"], {"unicode": "☕"}, [uuid(30)])
            terminal = self.open(server)
            try:
                self.right_click(terminal, "Mensagem 0001")
                self.click(terminal, "Ver quem reagiu")
                self.wait(terminal, "Quem reagiu")
                self.wait(terminal, "Autor")
                server.disconnect()
                self.settled(
                    terminal, lambda: "Quem reagiu" not in self.screen(terminal), seconds=10
                )
                self.wait(terminal, "Mensagem 0001")
            finally:
                self.assertTrue(terminal.close())

    def test_ws_absolute_counts_remove_empty_groups_and_reject_invalid_emoji(self):
        with InteractionMock(count=1) as server:
            terminal = self.open(server)
            try:
                self.wait(terminal, "Mensagem 0001")
                event = dict(
                    type="react_update",
                    message_id=server.messages[0]["id"],
                    emoji_id=None,
                    unicode="☕",
                    count=4,
                )
                server.emit(event)
                self.wait(terminal, "[☕ 4]")
                server.emit(dict(event, count=0))
                self.settled(terminal, lambda: "[☕" not in self.screen(terminal))
                server.emit(dict(event, unicode="\x1b]52;c;INJECT\x07"))
                terminal.read(0.2)
                self.assertNotIn(b"\x1b]52;c;INJECT", terminal.output)
                server.emit(dict(event, count=-1))
                terminal.read(0.1)
                self.assertNotIn("[☕", self.screen(terminal))
            finally:
                self.assertTrue(terminal.close())


if __name__ == "__main__":
    test_main(1, verbosity=2)
