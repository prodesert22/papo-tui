"""Full R8 UI with synthetic HTTP/WS fixtures."""

from test_context import main as test_main

import json
from pathlib import Path
import tempfile
import time
from r8_mock import R8Mock, DM, AUTHOR, uuid
from history_mock import CHANNEL, OTHER
from terminal_support import UNREAD_DOT, wait_for_screen


import terminal_discovery as support


class R8Terminal(support.R8Terminal):
    def test_notification_opens_centers_and_highlights_first_page_and_loaded_target(self):
        for already_open in (False, True):
            with self.subTest(already_open=already_open), R8Mock(count=1) as server:
                target = self.notification_target(server, 60, 30)
                terminal = self.login(server)
                terminal.resize(32, 100)
                if already_open:
                    self.wait(terminal, "Mensagem 0060")
                else:
                    terminal.click(5, 4)
                    self.wait(terminal, "Conteúdo do outro canal")
                before = sum("/messages" in path for _, path, _, _ in server.requests)
                self.open_notification_target(terminal)
                self.assert_centered_target(terminal, target["content"])
                after = sum("/messages" in path for _, path, _, _ in server.requests)
                # The target is in the open window, or in the cached window of
                # # geral, which was read before switching to # outro.
                self.assertEqual(after - before, 0)
                # Reaching the latest message of # geral registered the read,
                # and the server marked the earlier notification with it.
                self.assertIn((CHANNEL, uuid(160)), server.channel_reads)
                self.assertTrue(server.notifications[0]["read"])
                self.assertEqual(server.marked, [])

    def test_notification_for_the_newest_message_reads_without_scrolling(self):
        # The target is centered; when the newest message is on screen too,
        # the conversation is read without scrolling down to it.
        with R8Mock(count=1) as server:
            target = server.other_rows()[0]
            channel = next(c for c in server.channels if c["id"] == OTHER)
            channel.update(last_message={"id": target["id"]}, last_read_message=None)
            server.notifications[0].update(
                message_id=target["id"],
                channel_id=OTHER,
                message_content="Notificação de destino",
                author_id=target["author_id"],
            )
            terminal = self.login(server)
            terminal.resize(32, 100)
            self.wait(terminal, "Mensagem 0003")
            self.assertNotIn((OTHER, target["id"]), server.channel_reads)
            self.open_notification_target(terminal)
            self.wait(terminal, target["content"])
            self.wait(terminal, "Foco: Seleção")
            end = time.monotonic() + 5
            while (OTHER, target["id"]) not in server.channel_reads and time.monotonic() < end:
                terminal.read(0.05)
            self.assertIn((OTHER, target["id"]), server.channel_reads)
            self.assertEqual(server.channel_reads.count((OTHER, target["id"])), 1)

    def test_old_notification_starts_at_its_own_time_instead_of_scanning(self):
        with R8Mock(count=1) as server:
            target = self.notification_target(server, 320, 40)
            # The message time is unknown to the client; the notification was
            # created right after message 0045 in the server timeline.
            hint = "2026-10-12T12:00:01Z"
            server.notifications[0]["created_at"] = hint
            for message in server.messages[45:]:
                message["created_at"] = "2026-10-12T12:00:02Z"
            terminal = self.login(server)
            terminal.resize(32, 100)
            terminal.click(5, 4)
            self.wait(terminal, "Conteúdo do outro canal")
            before = len(server.requests)
            self.open_notification_target(terminal)
            self.assert_centered_target(terminal, target["content"])
            reads = [
                path
                for method, path, _, _ in server.requests[before:]
                if method == "GET" and CHANNEL + "/messages" in path
            ]
            # One page ending at the notification time, not a walk from the end.
            # The latest page of # geral is already cached from the first read.
            self.assertEqual(len(reads), 1, reads)
            self.assertIn("last_id=ffffffff-ffff-ffff-ffff-ffffffffffff", reads[0])
            self.assertIn("since=2026-10-12T12%3A00%3A01Z", reads[0])
            message_reads = [path for method, path, _, _ in server.requests if "/messages?" in path]
            self.assertTrue(all("limit=100" in path for path in message_reads), message_reads)

    def test_notification_opens_old_webhook_target_from_another_channel(self):
        from history_mock import OTHER

        with R8Mock(count=1) as server:
            target = self.notification_target(server, 320, 40)
            target.update(
                author_id=None, webhook_id=uuid(701), external_author=dict(name="Bot de entregas")
            )
            server.notifications[0]["author_id"] = None
            terminal = self.login(server)
            terminal.resize(32, 100)
            terminal.click(5, 4)
            self.wait(terminal, "Conteúdo do outro canal")
            terminal.send("\x04")
            self.wait(terminal, "Autor ainda não carregado")
            self.assertEqual(
                sum(CHANNEL + "/messages" in path for _, path, _, _ in server.requests), 1
            )
            terminal.send("\n\n")
            self.assert_centered_target(terminal, target["content"])
            self.wait(terminal, "Bot de entregas")
            reads = [
                path
                for method, path, _, _ in server.requests
                if method == "GET" and "/messages" in path
            ]
            self.assertGreaterEqual(sum(CHANNEL in path for path in reads), 4)
            self.assertEqual(sum(OTHER in path for path in reads), 1)

    def test_notification_resolves_active_webhook_name_and_keeps_it_after_partial_event(self):

        with R8Mock(count=1) as server:
            target = self.notification_target(server, 220, 40)
            target.update(
                author_id=None, webhook_id=uuid(702), external_author=dict(name="Bot antigo")
            )
            server.notifications[0]["author_id"] = None
            terminal = self.login(server)
            terminal.resize(32, 100)
            terminal.click(4, 4)
            self.wait(terminal, "Mensagem 0220")
            terminal.send("\x04")
            self.wait(terminal, "Bot antigo")
            self.assertNotIn("Webhook / autor removido", "\n".join(terminal.screen.display))
            terminal.send("\x1b")
            self.wait(terminal, "Mensagem 0220")
            terminal.click(5, 4)
            self.wait(terminal, "Conteúdo do outro canal")
            before = sum(CHANNEL + "/messages" in path for _, path, _, _ in server.requests)
            partial = dict(target, type="message")
            partial.pop("external_author")
            partial.pop("webhook_id")
            server.emit(partial)
            terminal.send("\x04")
            self.wait(terminal, "Bot antigo")
            terminal.read(0.3)
            self.assertEqual(
                before, sum(CHANNEL + "/messages" in path for _, path, _, _ in server.requests)
            )

    def test_notification_target_stays_centered_when_content_above_changes(self):

        with R8Mock(count=1) as server:
            target = self.notification_target(server, 320, 40)
            terminal = self.login(server)
            terminal.resize(32, 100)
            self.open_notification_target(terminal)
            self.assert_centered_target(terminal, target["content"])
            # A late layout change before an old target must not move the
            # selected message down or out of the viewport.
            server.emit(
                dict(
                    type="message_edit",
                    id=server.messages[38]["id"],
                    channel_id=CHANNEL,
                    content="\n".join(f"Linha tardia {i}" for i in range(12)),
                    edited_at="2026-10-16T12:00:00Z",
                )
            )
            self.wait(terminal, "Linha tardia 11")
            self.assert_centered_target(terminal, target["content"])
            terminal.resize(40, 120)
            self.wait(terminal, target["content"])
            terminal.read(0.2)
            row = next(
                i for i, line in enumerate(terminal.screen.display) if target["content"] in line
            )
            self.assertLessEqual(abs(row - 19), 2)
            # Wheel input releases centering instead of snapping back on the
            # next footer/media redraw. Down/up continue normal message selection.
            terminal.send("\x1b[<64;40;18M")
            terminal.read(0.3)
            moved = next(
                i for i, line in enumerate(terminal.screen.display) if target["content"] in line
            )
            self.assertGreater(moved, row)
            terminal.resize(40, 130)
            terminal.read(0.5)
            self.assertEqual(
                moved,
                next(
                    i for i, line in enumerate(terminal.screen.display) if target["content"] in line
                ),
            )
            terminal.send("\x1bOB\x1bOA")
            self.wait(terminal, target["content"])

    def test_notification_with_null_author_uses_the_loaded_message_author(self):
        with R8Mock(count=1) as server:
            target = self.notification_target(server, 3, 2)
            target["author_id"] = AUTHOR
            server.notifications[0]["author_id"] = None
            terminal = self.login(server)
            terminal.click(4, 4)
            self.wait(terminal, "Mensagem 0003")
            terminal.send("\x04")
            self.wait(terminal, "Bia")
            self.assertNotIn("Autor ainda não carregado", "\n".join(terminal.screen.display))

    def test_notification_keeps_message_target_while_resolving_unlisted_dm(self):
        from r8_mock import dm

        with R8Mock(count=1) as server:
            server.dms = []
            server.dm_messages = [
                dict(server.message(1000 + i), channel_id=DM, author_id=AUTHOR)
                for i in range(1, 41)
            ]
            target = server.dm_messages[19]
            server.notifications[0].update(
                channel_id=DM, message_id=target["id"], message_content="Notificação de destino"
            )
            original = server.api_handler

            def route(method, path, body):
                if method == "GET" and path.split("?")[0].endswith("/dms/" + DM):
                    return 200, dm()
                return original(method, path, body)

            server.api_handler = route
            terminal = self.login(server)
            terminal.resize(32, 100)
            self.open_notification_target(terminal)
            self.assert_centered_target(terminal, target["content"])
            self.assertTrue(any("/dms/" + DM in request[1] for request in server.requests))
            self.assertEqual(server.opens, 1)

    def test_notification_lookup_failure_requires_retry_and_preserves_target(self):
        with R8Mock(count=1) as server:
            target = self.notification_target(server, 220, 40)
            original = server.api_handler
            unavailable = True

            def route(method, path, body):
                if method == "GET" and "/messages?" in path and "last_id=" in path and unavailable:
                    return 503, None
                return original(method, path, body)

            server.api_handler = route
            terminal = self.login(server)
            terminal.resize(32, 100)
            self.open_notification_target(terminal)
            self.wait(terminal, "Falha ao localizar mensagem")
            before = sum("/messages" in request[1] for request in server.requests)
            terminal.read(0.4)
            self.assertEqual(before, sum("/messages" in request[1] for request in server.requests))
            unavailable = False
            terminal.send("\x12")
            self.assert_centered_target(terminal, target["content"])

    def test_notification_hidden_dm_open_failure_is_not_retried_automatically(self):
        from r8_mock import dm

        for status, notice in ((403, "Acesso recusado"), (429, "Limite de requisições")):
            with self.subTest(status=status), R8Mock(count=1) as server:
                server.dms = []
                server.notifications[0].update(
                    channel_id=DM, message_id=uuid(101), message_content="Notificação de destino"
                )
                original = server.api_handler
                fail_open = True

                def route(method, path, body):
                    if method == "GET" and path.split("?")[0].endswith("/dms/" + DM):
                        return 200, dm()
                    if method == "POST" and path.endswith("/dms") and fail_open:
                        server.opens += 1
                        return status, None
                    return original(method, path, body)

                server.api_handler = route
                terminal = self.login(server)
                terminal.resize(32, 100)
                self.open_notification_target(terminal)
                self.wait(terminal, notice)
                terminal.read(0.4)
                self.assertEqual(server.opens, 1)
                self.assert_initial_history_only(server)
                fail_open = False
                self.wait(terminal, "Não foi possível abrir a conversa.")
                terminal.send("\n")
                self.wait(terminal, "Mensagem direta")
                self.wait(terminal, "Foco: Seleção")
                self.assertEqual(server.opens, 2)

    def test_cancel_notification_location_ignores_hidden_dm_resolution_and_open_receipts(self):
        from r8_mock import dm

        for phase in ("GET", "POST"):
            with self.subTest(phase=phase), R8Mock(count=1) as server:
                server.dms = []
                server.notifications[0].update(
                    channel_id=DM, message_id=uuid(101), message_content="Notificação de destino"
                )
                original = server.api_handler

                def route(method, path, body):
                    if method == "GET" and path.split("?")[0].endswith("/dms/" + DM):
                        if phase == "GET":
                            server.withhold(0.7)
                        return 200, dm()
                    if method == "POST" and path.endswith("/dms") and phase == "POST":
                        server.withhold(0.7)
                    return original(method, path, body)

                server.api_handler = route
                terminal = self.login(server)
                terminal.resize(32, 100)
                self.open_notification_target(terminal)
                self.wait(terminal, "Localizando mensagem…")
                deadline = time.monotonic() + 4
                while time.monotonic() < deadline and not any(
                    method == phase and (path.endswith("/dms") or path.endswith("/dms/" + DM))
                    for method, path, _, _ in server.requests
                ):
                    terminal.read(0.03)
                self.assertTrue(
                    any(
                        method == phase and (path.endswith("/dms") or path.endswith("/dms/" + DM))
                        for method, path, _, _ in server.requests
                    )
                )
                terminal.send("\x1b")
                self.wait(terminal, "Detalhes da notificação")
                terminal.read(1)
                self.wait(terminal, "Detalhes da notificação")
                self.assert_initial_history_only(server)
                self.assertEqual(server.opens, 0 if phase == "GET" else 1)

    def test_notification_reports_missing_target_without_selecting_another_message(self):
        with R8Mock(count=1) as server:
            target = self.notification_target(server, 60, 30)
            server.messages.remove(target)
            terminal = self.login(server)
            terminal.resize(32, 100)
            self.open_notification_target(terminal)
            self.wait(terminal, "Mensagem não disponível")
            self.assertNotIn("Foco: Seleção", "\n".join(terminal.screen.display))
            before = sum("/messages" in request[1] for request in server.requests)
            terminal.read(0.4)
            self.assertEqual(before, sum("/messages" in request[1] for request in server.requests))

    def test_conversation_selector_search_scroll_empty_and_mouse_selection(self):
        from history_mock import OTHER

        with R8Mock(count=3) as server:
            server.notifications[1]["channel_id"] = OTHER
            server.notifications[2]["channel_id"] = DM
            server.channels += [
                dict(
                    id=uuid(7000 + i),
                    name=f"Canal {i:02d}",
                    type="text",
                    position=10 + i,
                    topic=None,
                )
                for i in range(30)
            ]
            t = self.login(server)
            t.resize(32, 140)
            t.send("\x04Aviso\t\x1bOC\n")
            self.wait(t, "Selecionar canal")
            t.send("\x1bOB\x1bOC")
            self.wait(t, "Selecionar DM")
            t.send("\x1bOB\x1bOD")
            self.wait(t, "Selecionar canal")
            t.send("\x1bOB\x1bOF")
            self.wait(t, "Canal 29")
            t.send("outro\n")
            self.wait(t, "Filtro: # outro")
            self.assertIn("Buscar: Aviso", "\n".join(t.screen.display))
            self.assertIn("Aviso 0002", "\n".join(t.screen.display))
            self.assertNotIn("Aviso 0001", "\n".join(t.screen.display))
            self.assertNotIn("Aviso 0003", "\n".join(t.screen.display))
            t.click(6, t.screen.display[6].index("[Nome]") + 2)
            self.wait(t, "Selecionar canal")
            t.send("inexistente\n")
            self.wait(t, "Nenhum canal encontrado")
            self.assertIn("Selecionar canal", "\n".join(t.screen.display))
            t.send("\x03geral")
            self.wait(t, "1 canal encontrado")
            t.click(7, 31)
            self.wait(t, "Filtro: # geral")
            self.assertIn("Aviso 0001", "\n".join(t.screen.display))
            self.assertNotIn("Aviso 0002", "\n".join(t.screen.display))
            t.click(6, t.screen.display[6].index("[Nome]") + 2)
            self.wait(t, "Selecionar canal")
            t.click(6, 85)
            self.wait(t, "Selecionar DM")
            t.send("@bob")
            self.wait(t, "Bia (@bob)")
            t.resize(14, 44)
            self.wait(t, "Selecionar DM")
            self.wait(t, "Bia (@bob)")
            t.send("\n")
            self.wait(t, "Filtro: DM: Bia")
            self.wait(t, "Aviso 0003")
            self.assertEqual(server.marked, [])
            self.assert_initial_history_only(server)

    def test_notification_arrows_reach_filters_without_editing_search(self):
        with R8Mock(count=3) as server:
            server.notifications[1]["channel_id"] = DM
            t = self.login(server)
            t.send("\x04\x1bOC")
            self.wait(t, "Filtro: Canais")
            self.assertIn("Filtro: Canais [Nome]", "\n".join(t.screen.display))
            self.assertNotIn("Selecionar", "\n".join(t.screen.display))
            self.assertTrue(t.screen.cursor.hidden)
            t.send("\x1bOC")
            self.wait(t, "Filtro: DMs")
            self.assertNotIn("Selecionar", "\n".join(t.screen.display))
            t.send("\x1bOD\n")
            self.wait(t, "Selecionar canal")
            self.assertFalse(t.screen.cursor.hidden)
            t.send("geral\n")
            self.wait(t, "Filtro: # geral")
            self.assertNotIn("Aviso 0002", "\n".join(t.screen.display))
            t.send("\x1b[<64;20;7M\t\n")
            self.wait(t, "Preferências")
            t.send("\x1b\x1bOA\x1bOC\n")
            self.wait(t, "Selecionar DM")
            t.send("@bob\n")
            self.wait(t, "Filtro: DM: Bia")
            self.wait(t, "Aviso 0002")
            self.assertNotIn("Aviso 0003", "\n".join(t.screen.display))
            t.send("\x1bOA\n")
            self.wait(t, "Selecionar DM")
            t.send("\x1b")
            self.wait(t, "Filtro: DM: Bia")
            t.send("\x1bOD")
            self.wait(t, "Filtro: Canais")
            self.assertIn("Filtro: Canais [Nome]", "\n".join(t.screen.display))
            self.assertNotIn("Selecionar", "\n".join(t.screen.display))
            t.send("\x1bOA")
            self.assertFalse(t.screen.cursor.hidden)
            t.send("\x1bOB\t\t\x1bOD")
            self.wait(t, "Data: antigas")
            self.assertTrue(t.screen.cursor.hidden)
            t.send("\x1bOB\x1bOC\n")
            self.wait(t, "Selecionar DM")
            t.send("\t\t\n")
            self.wait(t, "Filtro: DMs")
            t.send("\n")
            self.wait(t, "Detalhes da notificação")
            self.wait(t, "Aviso 0002")
            self.assertEqual(server.marked, [[uuid(4002)]])

    def test_notification_search_mentions_conversation_filters_and_precise_date_order(self):
        with R8Mock(count=3) as server:
            server.notifications[0].update(
                message_content="Mais recente @mention(<@" + uuid(21) + ">)",
                created_at="2026-10-15T12:00:00.123457Z",
            )
            server.notifications[1].update(
                channel_id=DM,
                message_content="Antiga direta",
                created_at="2026-10-15T08:00:00.123456-04:00",
            )
            server.notifications[2].update(
                message_content="Outra no canal", created_at="2026-10-15T12:00:00.123456Z"
            )
            t = self.login(server)
            t.resize(32, 140)
            t.send("\x04")
            self.wait(t, "@Apelido")
            top, left = 3, 25
            self.assertIn("Filtro: Todos [Nome]", t.screen.display[top + 3])
            self.assertIn("Mais recente", t.screen.display[top + 4])
            self.assertNotIn("@mention(", "\n".join(t.screen.display))
            self.assertEqual(server.marked, [])
            t.click(top + 3, left + 60)
            self.wait(t, "Data: antigas")
            self.assertIn("Antiga direta", t.screen.display[top + 4])
            t.click(top + 3, left + 6)
            self.wait(t, "Filtro: Canais")
            self.assertIn("Filtro: Canais [Nome]", "\n".join(t.screen.display))
            self.assertNotIn("Selecionar", "\n".join(t.screen.display))
            t.click(top + 3, left + 6)
            self.wait(t, "Filtro: DMs")
            self.assertNotIn("Selecionar", "\n".join(t.screen.display))
            t.click(top + 3, left + 6)
            self.wait(t, "Filtro: Todos")
            t.click(top + 3, left + 6)
            self.wait(t, "Filtro: Canais")
            t.click(top + 3, t.screen.display[top + 3].index("[Nome]") + 2)
            self.wait(t, "Selecionar canal")
            t.send("\t\t\n")
            self.wait(t, "Filtro: Canais")
            self.assertNotIn("Antiga direta", "\n".join(t.screen.display))
            t.send("\x1bOC\n")
            self.wait(t, "Selecionar DM")
            t.send("\t\t\n")
            self.wait(t, "Antiga direta")
            self.assertNotIn("Mais recente", "\n".join(t.screen.display))
            self.assertNotIn("Outra no canal", "\n".join(t.screen.display))
            t.send("\x1bOD\n")
            self.wait(t, "Selecionar canal")
            t.send("geral\n")
            self.wait(t, "Filtro: # geral")
            self.wait(t, "Mais recente")
            self.assertNotIn("Antiga direta", "\n".join(t.screen.display))
            t.send("\x1bOA\t\t\x1bOD")
            self.wait(t, "Data: recentes")
            self.assertIn("Mais recente", t.screen.display[top + 4])
            t.send("apelido")
            self.wait(t, "1 resultados")
            self.assertFalse(t.screen.cursor.hidden)
            self.assertEqual(t.screen.cursor.y, top + 2)
            self.assertNotIn("Outra no canal", "\n".join(t.screen.display))
            self.assertEqual(server.marked, [])
            self.assert_initial_history_only(server)
            t.send("\n\n")
            self.wait(t, "Detalhes da notificação")
            self.wait(t, "@Apelido")
            self.assertNotIn("@mention(", "\n".join(t.screen.display))
            end = time.monotonic() + 4
            while not server.marked and time.monotonic() < end:
                t.read(0.03)
            self.assertEqual(server.marked, [[uuid(4001)]])
            t.send("\x1b")
            t.resize(14, 44)
            self.wait(t, "Buscar:")
            self.wait(t, "@Apelido")
            t.send("\x03inexistente")
            self.wait(t, "Nenhuma notificação")
            t.send("\x03" + "x" * 70 + "\x1bOHinicio")
            self.assertEqual(t.screen.cursor.x, 18)
            self.assertIn("Buscar: inicio", "\n".join(t.screen.display))
            t.send("\x1bOF")
            t.click(3, 14)
            self.assertEqual(t.screen.cursor.x, 14)

    def test_mentions_reach_the_center_after_the_server_comes_back(self):
        with R8Mock(count=0) as server:
            t = self.login(server, environment={"KITTY_WINDOW_ID": "badge-fixture"})
            self.wait(t, "Tempo real conectado")
            server.offline = True
            server.disconnect()
            self.wait(t, "Servidor offline")
            # Leave it offline long enough for the client's own refreshes to fail.
            t.read(3)
            server.offline = False
            content = "Olá @mention(<@" + uuid(1) + ">)"
            mention = dict(server.message(50), author_id=AUTHOR, content=content)
            server.emit(dict(mention, type="message"))
            server.notifications = [
                dict(
                    id=uuid(9060),
                    message_id=mention["id"],
                    channel_id=CHANNEL,
                    author_id=AUTHOR,
                    message_content=content,
                    read=False,
                    created_at=mention["created_at"],
                )
            ]
            server.emit(
                dict(
                    type="new_notification",
                    id=uuid(9060),
                    user_id=AUTHOR,
                    message_id=mention["id"],
                    message_content=content,
                )
            )
            # Sent before the client noticed the server was back: realtime
            # missed it, so it must come from the notifications reloaded on
            # reconnection.
            end = time.monotonic() + 40
            while "1 notificação" not in t.screen.display[-2] and time.monotonic() < end:
                t.read(0.05)
            self.assertIn("1 notificação", t.screen.display[-2], "\n".join(t.screen.display))
            self.assertIn("[Comunidade 1]", t.screen.display[0])

    def test_webhook_notification_uses_cached_author_and_red_mention_badges(self):
        with R8Mock(count=0) as server:
            t = self.login(server, environment={"KITTY_WINDOW_ID": "badge-fixture"})
            self.assertIn("Ctrl+G: ajuda", t.screen.display[-2])
            content = "Olá @mention(<@" + uuid(1) + ">)"
            webhook = dict(
                server.message(50),
                author_id=None,
                content=content,
                webhook_id=uuid(700),
                external_author=dict(name="Bot de avisos"),
            )
            server.emit(dict(webhook, type="message"))
            # A mention is kept by the server, so it reaches the center.
            server.notifications = [
                dict(
                    id=uuid(9050),
                    message_id=webhook["id"],
                    channel_id=CHANNEL,
                    author_id=None,
                    message_content=content,
                    read=False,
                    created_at=webhook["created_at"],
                )
            ]
            server.emit(
                dict(
                    type="new_notification",
                    id=uuid(9050),
                    user_id=None,
                    message_id=webhook["id"],
                    message_content=content,
                )
            )
            self.wait(t, "❶")
            self.assertIn("[Comunidade 1]", t.screen.display[0])
            self.assertEqual(t.screen.buffer[4][23].data, "❶")
            self.assertEqual(t.screen.buffer[4][23].fg, "ff0000")
            t.send("\x04")
            self.wait(t, "Bot de avisos")
            self.assertNotIn("Autor indisponível", "\n".join(t.screen.display))
            self.assert_initial_history_only(server)
            t.send("\n")
            self.wait(t, "Detalhes da notificação")
            self.wait(t, "Bot de avisos")
            t.send("\x1b\x1b")
            self.wait(t, "[Canais]")
            # Back at the latest message of the open channel, the read is
            # registered and its dot clears; the unread DM keeps the server dot.
            end = time.monotonic() + 5
            while (CHANNEL, webhook["id"]) not in server.channel_reads and time.monotonic() < end:
                t.read(0.03)
            self.assertIn((CHANNEL, webhook["id"]), server.channel_reads)
            end = time.monotonic() + 4
            while t.screen.buffer[4][23].data == UNREAD_DOT and time.monotonic() < end:
                t.read(0.03)
            self.assertNotEqual(t.screen.buffer[4][23].data, UNREAD_DOT)
            self.assertIn("[Comunidade 0]", t.screen.display[0])
            self.assertNotIn("❶", t.screen.display[0])
            # Opening its details marked the server's record read.
            self.assertEqual(server.marked, [[uuid(9050)]])

    def test_loaded_webhook_author_survives_conversation_change_and_missing_metadata_is_explicit(
        self,
    ):
        from history_mock import OTHER

        with R8Mock(count=2) as server:
            server.messages[0].update(
                author_id=None, webhook_id=uuid(701), external_author=dict(name="Webhook histórico")
            )
            server.notifications[0].update(
                author_id=None,
                message_id=server.messages[0]["id"],
                message_content="Aviso do webhook",
            )
            server.notifications[1].update(author_id=None, message_content="Sem metadados")
            original = server.api_handler

            def route(method, path, body):
                if path.split("?")[0].endswith("/channels/" + OTHER + "/messages"):
                    # Real message UUIDs are unique within an instance. The
                    # generic fixture reuses message(1) in both channels.
                    return 200, dict(
                        channel_id=OTHER,
                        has_more=False,
                        messages=[
                            dict(
                                server.message(99),
                                channel_id=OTHER,
                                content="Conteúdo do outro canal",
                            )
                        ],
                    )
                return original(method, path, body)

            server.api_handler = route
            t = self.login(server)
            t.click(4, 4)
            self.wait(t, "Mensagem 0003")
            t.click(5, 4)
            self.wait(t, "Conteúdo do outro canal")
            t.send("\x04")
            self.wait(t, "Webhook histórico")
            self.wait(t, "Autor ainda não carregado")
            self.assertNotIn("Autor indisponível", "\n".join(t.screen.display))

    def test_multiple_unread_mentions_are_counted_on_server_and_channel(self):
        with R8Mock(count=12) as server:
            for n in server.notifications:
                n["message_content"] = "Aviso @mention(<@" + uuid(1) + ">)"
            t = self.login(server, environment={"KITTY_WINDOW_ID": "badge-fixture"})
            self.wait(t, "(12)")
            self.assertIn("[Comunidade 12]", t.screen.display[0])
            self.assertIn("(12)", t.screen.display[4])
            self.assertEqual(t.screen.buffer[4][20].fg, "ff0000")
            self.assert_initial_history_only(server)
            t.resize(32, 140)
            t.send("\x04\n")
            self.wait(t, "Detalhes da notificação")
            self.wait(t, "(11)")
            self.assertIn("[Comunidade 11]", t.screen.display[0])
            t.send("\x1b\x1b")
            self.assertIn("(11)", t.screen.display[4])

    def test_notification_without_message_metadata_still_lights_server_dot(self):
        with R8Mock(count=0) as server:
            for channel in server.channels:
                channel["last_read_message"] = channel.get("last_message", {}).get("id")
            server.dms[0].update(last_message=None, unread_count=0)
            t = self.login(server)
            self.assertIn("[Comunidade]", t.screen.display[0])
            server.emit(
                dict(
                    type="new_notification",
                    id=uuid(9090),
                    user_id=AUTHOR,
                    message_id=uuid(9091),
                    message_content="Aviso sem metadados",
                )
            )
            end = time.monotonic() + 5
            while "[Comunidade 0]" not in t.screen.display[0] and time.monotonic() < end:
                t.read(0.03)
            self.assertIn("[Comunidade 0]", t.screen.display[0])
            # Without a server record it is not a notification-center item.
            t.read(0.5)
            self.assertNotIn("notificação", t.screen.display[-2])
            self.assert_initial_history_only(server)

    def test_text_server_counter_is_red_and_inside_delimiters(self):
        for mode in ("normal", "light", "ultralight"):
            with self.subTest(mode=mode), R8Mock(count=12) as server:
                root = tempfile.TemporaryDirectory(prefix="papo-badge-mode-")
                self.addCleanup(root.cleanup)
                config = Path(root.name, "papo-tui", "config.json")
                config.parent.mkdir()
                config.write_text(
                    json.dumps(
                        dict(
                            version=4,
                            profiles=[],
                            selected_profile=None,
                            app_mode=mode,
                            requests_per_second=10,
                            request_burst=25,
                            desktop_notifications=False,
                            notification_preview=False,
                        )
                    )
                )
                config.chmod(0o600)
                for n in server.notifications:
                    n["message_content"] = "@mention(<@" + uuid(1) + ">)"
                t = self.login(
                    server,
                    environment={
                        "XDG_CONFIG_HOME": root.name,
                        "KITTY_WINDOW_ID": "badge-fixture",
                        "TERM_PROGRAM": "",
                        "TERM": "xterm-256color",
                    },
                )
                self.wait(t, "[Comunidade 12]")

                line = t.screen.display[0]
                start = line.index("12]")
                self.assertEqual(t.screen.buffer[0][start].fg, "ff0000")
                self.assertEqual(t.screen.buffer[0][start + 1].fg, "ff0000")
                self.assertNotEqual(t.screen.buffer[0][start + 2].fg, "ff0000")
                t.resize(14, 44)
                self.wait(t, "[Comunidade 12]")

    def test_paginated_notifications_do_not_add_plus_to_the_server_badge(self):
        with R8Mock(count=105) as server:
            for n in server.notifications:
                n["message_content"] = "@mention(<@" + uuid(1) + ">)"
            terminal = self.login(server)
            self.wait(terminal, "[Comunidade 100]")
            self.assertNotIn("+", terminal.screen.display[1].split("]", 1)[0])

    def test_focused_selected_tab_uses_white_text(self):
        def first_cell(t, row, label):
            return t.screen.buffer[row][t.screen.display[row].index(label) + 1]

        with R8Mock(count=1) as server:
            t = self.login(server)
            self.wait(t, "Mensagem 0001")
            # Colors are compared, not named, because the theme may redefine
            # them. The add tab has the theme's text color, not the white of
            # the focused item, so the focused tab is told apart from it.
            text = first_cell(t, 0, "+ Adicionar").fg
            t.click(0, t.screen.display[0].index("[Comunidade") + 1)
            self.wait(t, "Foco: Servidores")
            cell = first_cell(t, 0, "[Comunidade")
            white = cell.fg
            self.assertNotEqual(white, text, cell)
            self.assertNotEqual(cell.bg, "default", cell)
            focus = cell.bg
            # The selected channel with the focus uses the same colors.
            t.send("\x1bOB")
            self.wait(t, "Foco: Canais")
            channel = next(i for i, line in enumerate(t.screen.display) if "# geral" in line[:25])
            cell = first_cell(t, channel, "# geral")
            self.assertEqual((cell.fg, cell.bg), (white, focus), cell)
            # Selected without focus, the tab keeps the orange accent.
            row = next(i for i, line in enumerate(t.screen.display) if "Mensagem 0001" in line)
            t.click(row, 40)
            self.wait(t, "Foco: Histórico")
            self.assertNotEqual(first_cell(t, 0, "[Comunidade").fg, white)
        with R8Mock(count=1) as server:
            # The Linux console shows the focused tab on the orange fill with
            # black text, without bold, which it would draw as gray.
            t = self.login(server, terminal_type="linux")
            self.wait(t, "Mensagem 0001")
            cell = first_cell(t, 0, "[Comunidade")
            self.assertEqual((cell.fg, cell.bg, cell.bold), ("black", "brown", False))

    def test_selected_channel_highlight_spans_the_gap_before_its_badge(self):
        with R8Mock(count=1) as server:
            t = self.login(server)
            self.wait(t, "Mensagem 0001")
            message = dict(server.message(2), id=uuid(778), channel_id=OTHER, content="Nova")
            server.emit(dict(message, type="message"))

            def outro():
                # An unread channel reads "# outro" with the red dot at the right.
                return next(
                    (i for i, line in enumerate(t.screen.display) if "outro" in line[:25]), 0
                )

            def until(condition):
                end = time.monotonic() + 5
                while not condition() and time.monotonic() < end:
                    t.read(0.03)
                self.assertTrue(condition(), "\n".join(t.screen.display))

            until(lambda: UNREAD_DOT in t.screen.display[outro()][:26])
            t.click(0, t.screen.display[0].index("[Comunidade") + 2)
            self.wait(t, "Foco: Servidores")
            t.send("\x1bOB\x1bOB")  # tabs -> list (# geral) -> # outro
            row = outro()
            line = t.screen.display[row]
            start, badge = line.index("#", 0, 26), line.index(UNREAD_DOT, 0, 26)
            name_end = line.index("outro", 0, 26) + len("outro")
            until(lambda: t.screen.buffer[row][start].bg not in ("default", "000000"))
            label = t.screen.buffer[row][start]
            gap = [t.screen.buffer[row][x].bg for x in range(name_end, badge)]
            self.assertTrue(gap)
            self.assertEqual(set(gap), {label.bg}, (label, gap))

    def test_account_box_keeps_its_background_when_the_channel_list_has_focus(self):
        with R8Mock(count=1) as server:
            t = self.login(server)
            self.wait(t, "Mensagem 0001")
            t.click(0, t.screen.display[0].index("[Comunidade") + 2)
            self.wait(t, "Foco: Servidores")
            t.send("\x1bOB")
            self.wait(t, "Foco: Canais")
            t.read(0.3)
            name = next(i for i, line in enumerate(t.screen.display) if "josé" in line[:26])
            # An empty row of the focused list shows its focus background.
            empty = next(i for i in range(4, name - 2) if not t.screen.display[i][2:24].strip())
            focus = t.screen.buffer[empty][5].bg
            self.assertNotIn(focus, ("default", "000000"))
            # Inside the account box, between its side borders, nothing takes it.
            for row in (name, name + 1):
                line = t.screen.display[row]
                left, right = line.index("x", 1) + 1, line.rindex("x", 0, 26)
                backgrounds = {t.screen.buffer[row][x].bg for x in range(left, right)}
                self.assertNotIn(focus, backgrounds, (row, backgrounds))

    def test_alt_arrows_move_the_focus_to_the_component_in_that_direction(self):
        alt = {"←": "\x1b[1;3D", "→": "\x1b[1;3C", "↑": "\x1b[1;3A", "↓": "\x1b[1;3B"}

        def focus(t):
            for line in (t.screen.display[-2], t.screen.display[1]):
                if "Foco:" in line:
                    return line[line.index("Foco:") + 5 :].split("  ●  ")[0].split("  ")[0].strip()
            return ""

        def press(t, sequence, expected):
            t.send(sequence)
            end = time.monotonic() + 4
            while focus(t) != expected and time.monotonic() < end:
                t.read(0.03)
            self.assertEqual(focus(t), expected, "\n".join(t.screen.display))

        with R8Mock(count=1) as server:
            t = self.login(server)
            self.wait(t, "Mensagem 0001")
            t.click(0, t.screen.display[0].index("[Comunidade") + 2)
            self.wait(t, "Foco: Servidores")
            for key, expected in (
                ("↓", "Canais/DMs"),
                ("↓", "Canais"),
                ("→", "Histórico"),
                ("↓", "Mensagem"),
                ("→", "Anexar"),
                ("→", "Emojis"),
                ("↑", "Histórico"),
                ("↑", "Buscar"),
                ("→", "Fixadas"),
                ("←", "Buscar"),
                ("↑", "Servidores"),
                ("↓", "Canais/DMs"),
            ):
                press(t, alt[key], expected)
            # Nothing lies above the tabs: the focus stays.
            press(t, alt["↑"], "Servidores")
            # Kitty may report the arrows with keypad CSI-u codes.
            press(t, alt["↓"], "Canais/DMs")
            press(t, "\x1b[1;3B", "Canais")
            press(t, "\x1b[57418;3u", "Histórico")
            press(t, "\x1b[57417;3u", "Canais")
            # Esc pressed just before an arrow is still Esc and an arrow: from
            # the tabs, Esc goes to the history, while Alt+↓ would reach
            # Canais/DMs.
            press(t, alt["↑"], "Canais/DMs")
            press(t, alt["↑"], "Servidores")
            press(t, "\x1b\x1bOB", "Histórico")
        with R8Mock(count=1) as server:
            # On narrow screens ← and → switch between the channels and the
            # conversation, which are shown one at a time.
            t = self.login(server)
            t.resize(24, 60)
            self.wait(t, "[Conversa]")
            t.click(0, 2)
            self.wait(t, "Foco: Servidores")
            press(t, alt["↓"], "Canais/DMs")
            press(t, alt["↓"], "Canais")
            press(t, alt["→"], "Histórico")
            self.assertIn("Mensagem 0001", "\n".join(t.screen.display))
            press(t, alt["←"], "Canais")

    def test_footer_hint_shows_where_each_alt_arrow_leads(self):
        alt = {"🡱": "\x1b[1;3A", "🡳": "\x1b[1;3B", "🡰": "\x1b[1;3D", "🡲": "\x1b[1;3C"}
        with R8Mock(count=1) as server:
            t = self.login(server)
            # Wide enough for every arrow beside the full connection notices.
            t.resize(30, 150)
            self.wait(t, "Mensagem 0001")
            row = next(i for i, line in enumerate(t.screen.display) if "Mensagem 0001" in line)
            t.click(row, 60)
            self.wait(t, "Foco: Histórico")
            self.wait(t, "Alt + ")
            footer = t.screen.display[-2]
            items = footer.strip("x ").split("  ●  ")
            self.assertEqual(items[0], "Foco: Histórico")
            self.assertTrue(items[-1].startswith("Ctrl+G: ajuda"), items)
            targets = {
                item.split(" ")[2]: item.split(" ", 3)[3]
                for item in items[1:-1]
                if item.startswith("Alt + ")
            }
            self.assertEqual(len(targets), len(items) - 2, items)
            self.assertEqual(targets, {"🡱": "Buscar", "🡳": "Mensagem", "🡰": "Canais"})
            # Each destination shown is where that Alt+arrow goes.
            for key, name in targets.items():
                t.send(alt[key])
                self.wait(t, "Foco: " + name + "  ●")
                t.click(row, 60)
                self.wait(t, "Foco: Histórico")
            # Notices keep their full text: on a narrower line the arrows yield.
            t.resize(30, 100)
            self.wait(t, "Foco: Histórico  ●  Ctrl+G: ajuda")
            self.assertNotIn("Alt + ", t.screen.display[-2])

    def test_basic_color_console_marks_the_focused_box_border(self):
        # The Linux console has 8 colors: focus backgrounds are as black as
        # the rest, so the focused box border must change color instead.
        with R8Mock(count=1) as server:
            t = self.login(server, terminal_type="linux")
            self.wait(t, "Mensagem 0001")
            self.wait(t, "Conversar em #geral")
            column = 40

            def rule_rows():
                return [
                    y
                    for y in range(len(t.screen.buffer))
                    if t.screen.buffer[y][column].data in ("q", "─")
                ]

            def colors(rows):
                return [t.screen.buffer[y][column].fg for y in rows]

            def until(condition):
                end = time.monotonic() + 4
                while not condition() and time.monotonic() < end:
                    t.read(0.03)
                self.assertTrue(condition(), "\n".join(t.screen.display))

            editor = next(y for y, line in enumerate(t.screen.display) if "Conversar em" in line)
            # The history separator, then the editor's top and bottom edges;
            # the frame's own edges above and below them are excluded.
            body = [y for y in rule_rows() if 2 < y < len(t.screen.buffer) - 4]
            separator = body[0]
            edges = [max(y for y in body if y < editor), min(y for y in body if y > editor)]
            # The console has no mouse reporting; move the focus by keyboard.
            t.send("\x1b[B\n")
            self.wait(t, "Foco: Histórico")
            until(lambda: colors([separator]) == ["brown"])
            self.assertEqual(colors(edges), ["white", "white"])
            t.send("x")  # Typing moves the focus to the editor.
            self.wait(t, "Foco: Mensagem")
            until(lambda: colors(edges) == ["brown", "brown"])
            self.assertEqual(colors([separator]), ["white"])
            t.send("\x1b")
            self.wait(t, "Foco: Histórico")
            t.send("\x1b[D")
            self.wait(t, "Foco: Canais")
            until(lambda: colors([separator] + edges) == ["white"] * 3)

    def test_black_background_and_sidebar_focus_include_both_buttons(self):
        with R8Mock(count=0) as server:
            t = self.login(server, environment={"KITTY_WINDOW_ID": "r8-theme-fixture"})
            # pyte leaves erase-only cells at "default". Sample actual label
            # glyphs after the channel frame is complete, independently of BCE.
            self.wait(t, "geral")
            self.assertIn(b"\x1b[48;5;16m\x1b[H\x1b[2J", t.output)
            deadline = time.monotonic() + 2
            while t.screen.buffer[5][4].bg == "default" and time.monotonic() < deadline:
                t.read(0.03)
            resting = t.screen.buffer[5][4].bg
            self.assertEqual(resting, "000000")
            self.assertEqual(t.screen.buffer[2][30].bg, resting)
            t.send("\t")
            self.wait(t, "Foco: Canais/DMs")
            focused = t.screen.buffer[5][4].bg
            self.assertNotEqual(focused, resting)
            t.send("\x1bOC")
            self.assertEqual(t.screen.buffer[5][4].bg, focused)
            t.send("\n\x1bOB")
            self.wait(t, "Foco: DMs")
            self.assertEqual(t.screen.buffer[5][4].bg, focused)
            t.send("\x1bOA")
            self.wait(t, "Foco: Canais/DMs")
            self.assertEqual(t.screen.buffer[5][4].bg, focused)
            t.click(2, 4)
            self.assertEqual(t.screen.buffer[5][4].bg, focused)
            t.send("\x1bOA")
            self.wait(t, "Foco: Servidores")
            self.assertEqual(t.screen.buffer[5][4].bg, resting)

    def test_backend_cursor_clears_badge_and_new_activity_relights_it(self):
        with R8Mock(count=3) as server:
            t = self.login(server)

            def badge(present):
                end = time.monotonic() + 4
                while (
                    t.screen.buffer[4][23].data == UNREAD_DOT
                ) != present and time.monotonic() < end:
                    t.read(0.03)
                self.assertEqual(t.screen.buffer[4][23].data == UNREAD_DOT, present)

            self.wait(t, "Mensagem 0003")
            badge(False)
            # Old notification IDs point outside the current history page.
            # Reading the conversation does not mark unrelated notifications.
            self.assertEqual(server.marked, [])
            self.assertTrue(all(not n["read"] for n in server.notifications))
            t.click(5, 4)
            fresh = server.message(4)
            server.messages.append(fresh)
            server.emit(dict(fresh, type="message"))
            badge(True)
            t.click(4, 4)
            self.wait(t, "Mensagem 0004")
            badge(False)

    def test_linux_console_unread_dot_uses_a_glyph_its_fonts_have(self):
        with R8Mock(count=3) as server:
            t = self.login(server, terminal_type="linux")
            self.wait(t, "Mensagem 0003")
            t.click(5, 4)
            fresh = server.message(4)
            server.messages.append(fresh)
            server.emit(dict(fresh, type="message"))
            end = time.monotonic() + 4
            while t.screen.buffer[4][23].data != "•" and time.monotonic() < end:
                t.read(0.03)
            self.assertEqual(t.screen.buffer[4][23].data, "•")
            self.assertNotIn(UNREAD_DOT, "\n".join(t.screen.display))

    def test_history_read_clears_even_if_backend_cursor_lags_but_failed_get_does_not(self):

        # Listing never reads on the server: reaching the latest message sends
        # PUT /channels/{id}/read once. The local cursor clears the dot even
        # when the server fails to store the read; a failed GET does not.
        for case in ("empty", "header-only", "denied", "cursor-write-failed"):
            with self.subTest(case=case), R8Mock(count=3) as server:
                for channel in server.channels:
                    if channel["id"] == CHANNEL:
                        channel["last_message"] = server.summary(server.message(3))
                original = server.api_handler

                def route(method, path, body):
                    if method == "PUT" and path.endswith("/channels/" + CHANNEL + "/read"):
                        if case == "cursor-write-failed":
                            server.channel_reads.append((CHANNEL, body["message_id"]))
                            return 500, None
                    elif "/channels/" + CHANNEL + "/messages" in path:
                        if case == "denied":
                            return 403, None
                        rows = (
                            []
                            if case == "empty"
                            else [
                                dict(server.message(3), content=None, embeds=None, attachments=[])
                            ]
                        )
                        channel = next(c for c in server.channels if c["id"] == CHANNEL)
                        channel["last_message"] = server.summary(rows[0]) if rows else None
                        return 200, dict(channel_id=CHANNEL, messages=rows, has_more=False)
                    return original(method, path, body)

                server.api_handler = route
                t = self.login(server)
                t.click(4, 4)
                end = time.monotonic() + 5
                while time.monotonic() < end:
                    t.read(0.03)
                    if case == "denied" and "permissão" in "\n".join(t.screen.display):
                        break
                    if case != "denied" and t.screen.buffer[4][23].data != UNREAD_DOT:
                        break
                self.assertEqual(t.screen.buffer[4][23].data == UNREAD_DOT, case == "denied")
                self.assertEqual(server.marked, [])
                reads = [r for r in server.channel_reads if r[0] == CHANNEL]
                if case in ("header-only", "cursor-write-failed"):
                    end = time.monotonic() + 5
                    while not reads and time.monotonic() < end:
                        t.read(0.03)
                        reads = [r for r in server.channel_reads if r[0] == CHANNEL]
                    t.read(0.5)
                    reads = [r for r in server.channel_reads if r[0] == CHANNEL]
                    self.assertEqual(reads, [(CHANNEL, uuid(103))])
                    self.assertNotEqual(t.screen.buffer[4][23].data, UNREAD_DOT)
                    self.assertEqual(
                        sum("/channels/" + CHANNEL + "/messages" in r[1] for r in server.requests),
                        1,
                    )
                else:
                    self.assertEqual(reads, [])

    def test_cursor_dots_overlay_buttons_and_long_names_and_ignore_notification_read(self):

        with R8Mock() as server:
            # Open the other channel initially so the long-named channel stays unread.
            for channel in server.channels:
                channel["last_read_message"] = None
                if channel["id"] == CHANNEL:
                    channel["name"] = "Um canal com nome longo demais 界"
                    channel["position"] = 3
                elif channel["id"] == OTHER:
                    channel["position"] = 2
            server.dms[0]["unread_count"] = 0
            server.dms[0]["last_message"] = None
            server.dms[0]["user"]["nickname"] = "Destinatário com nome muito longo 界"
            t = self.login(server, environment={"KITTY_WINDOW_ID": "r8-theme-fixture"})

            # A group's dot, or a DM's badge: the dot, or its unread count.
            badges = UNREAD_DOT + "❶❷❸❹❺❻❼❽❾❿"

            def dot(row, column, present=True):
                end = time.monotonic() + 4
                while (
                    t.screen.buffer[row][column].data in badges
                ) != present and time.monotonic() < end:
                    t.read(0.03)
                cell = t.screen.buffer[row][column]
                self.assertEqual(cell.data in badges, present)
                if present:
                    self.assertEqual(cell.fg, "ff0000")
                return cell

            # The backend cursor lights both the channel and its group without
            # fetching any inactive histories.
            # Each dot sits inside its tab, after the name; the Canais tab is
            # two cells wider with its dot, which is where the DMs tab starts.
            dot(2, 10)
            dot(5, 23)
            dot(2, 18, False)
            self.assert_initial_history_only(server, OTHER)
            t.click(2, 4)
            group = dot(2, 10)
            self.assertEqual(group.bg, t.screen.buffer[2][3].bg)
            t.send("\x1bOB\x1bOB")
            self.wait(t, "Foco: Canais")
            cell = dot(5, 23)
            self.assertEqual(cell.bg, t.screen.buffer[5][4].bg)
            # While the channel is still unread, add a notification in the DM.
            message = dict(server.message(50), channel_id=DM, author_id=AUTHOR)
            server.emit(dict(message, type="message"))
            server.emit(
                dict(
                    type="new_notification",
                    id=uuid(9000),
                    user_id=AUTHOR,
                    message_id=message["id"],
                    message_content="Nova mensagem",
                )
            )
            dot(2, 18)
            t.click(2, 13)
            dot(3, 23)
            tabs = "".join(t.screen.buffer[2][column].data for column in range(2, 20))
            self.assertEqual(tabs, f" Canais {UNREAD_DOT}   DMs {UNREAD_DOT} ")
            self.assert_initial_history_only(server, OTHER)
            t.resize(18, 60)
            dot(3, 10)
            dot(3, 18)
            dot(4, 57)
            # Reading a central notification does not advance the conversation
            # cursor. Both conversation badges remain on.
            t.send("\x04")
            self.wait(t, "Aviso 0001")
            t.send("\n")
            self.wait(t, "Detalhes da notificação")
            t.send("\x1b\x1b")
            dot(3, 10)
            dot(3, 18)
            dot(4, 57)
            self.assertEqual(server.marked, [[uuid(4001)]])
            # GET history persists the read cursor; a metadata refresh confirms
            # it and clears the DM indicators, independently of the channel.
            server.dm_messages = [message]
            t.send("\x1bOB\n")
            self.wait(t, "Mensagem 0050")
            t.read(0.3)
            t.send("\x1bOD")
            self.wait(t, "Foco: DMs")
            dot(3, 18, False)
            dot(4, 57, False)
            dot(3, 10)

    def test_new_process_uses_persisted_channel_and_dm_cursors(self):
        with R8Mock(count=3) as server:
            t = self.login(server)
            t.click(4, 4)
            self.wait(t, "Mensagem 0003")
            t.click(2, 13)
            self.wait(t, "Bia")
            t.send("\x1bOB\n")
            self.wait(t, "Mensagem direta")
            t.read(0.5)
            self.assertTrue(all(not n["read"] for n in server.notifications))
            before = sum("/messages" in r[1] for r in server.requests)
            restarted = self.login(server)
            restarted.read(0.5)
            for row, column in ((5, 10), (5, 19), (7, 23)):
                self.assertNotEqual(restarted.screen.buffer[row][column].data, UNREAD_DOT)
            restarted.click(2, 13)
            self.wait(restarted, "Bia")
            self.assertNotEqual(restarted.screen.buffer[3][23].data, UNREAD_DOT)
            self.assertEqual(sum("/messages" in r[1] for r in server.requests), before + 1)

    def test_startup_reads_notifications_before_the_server_cursor_without_stale_dots(self):
        with R8Mock(count=2) as server:
            # Open "outro" first, so these closed channels keep the server state.
            for channel in server.channels:
                if channel["id"] == CHANNEL:
                    channel["position"] = 3
                    # Read on another device, then your own reply is the latest.
                    channel["last_read_message"] = uuid(103)
                    channel["last_read_at"] = "2026-10-12T12:05:00Z"
                    channel["last_message"] = dict(
                        id=uuid(104), created_at="2026-10-12T12:30:00Z", author_id=uuid(1)
                    )
                elif channel["id"] == OTHER:
                    channel["position"] = 2
            # The last read message was deleted; the latest is older than the read.
            server.channels.append(
                dict(
                    id=uuid(13),
                    name="apagado",
                    position=5,
                    topic=None,
                    type="text",
                    last_message=dict(id=uuid(102), created_at="2026-10-12T12:00:00Z"),
                    last_read_message=uuid(199),
                    last_read_at="2026-10-12T12:05:00Z",
                )
            )
            server.dms[0]["last_read_message"] = server.dm_messages[0]["id"]
            server.dms[0]["unread_count"] = 0
            server.notifications[0]["created_at"] = "2026-10-12T11:00:00Z"
            server.notifications[1]["created_at"] = "2026-10-12T12:20:00Z"
            t = self.login(server)
            end = time.monotonic() + 5
            while not server.channel_reads and time.monotonic() < end:
                t.read(0.03)
            # The read is registered again at the server's own position, without
            # fetching history; the server marks only the notification before it.
            self.assertEqual(server.channel_reads, [(CHANNEL, uuid(103))])
            self.wait(t, "1 notificação")
            t.read(0.3)
            self.assertEqual(server.channel_reads, [(CHANNEL, uuid(103))])
            self.assertEqual([n["read"] for n in server.notifications], [True, False])
            self.assertEqual(server.marked, [])
            for name in ("geral", "apagado"):
                line = next(line for line in t.screen.display if name in line)
                self.assertNotIn(UNREAD_DOT, line, name)
            self.assert_initial_history_only(server, OTHER)

    def test_restart_reopens_the_last_direct_message(self):
        with R8Mock(count=3) as server, tempfile.TemporaryDirectory(prefix="r8-view-") as state:
            environment = {"XDG_STATE_HOME": state}
            t = self.login(server, environment=environment)
            t.click(2, 13)
            self.wait(t, "Bia")
            t.send("\x1bOB\n")
            self.wait(t, "DM com Bia · Histórico")
            self.wait(t, "Mensagem direta")
            t.close()
            # DMs are listed after the channels; the restart still waits for
            # the last conversation instead of opening the first channel.
            restarted = self.login(server, opened="DMs", environment=environment)
            self.wait(restarted, "DM com Bia · Histórico")
            self.wait(restarted, "Mensagem direta")
            self.assertNotIn("# geral · Histórico", "\n".join(restarted.screen.display))

    def test_restart_preserves_reading_when_remote_cursor_stays_old(self):
        with R8Mock(count=3) as server, tempfile.TemporaryDirectory(prefix="r8-reading-") as state:
            server.touch_read = lambda _channel, _messages: None
            environment = {"XDG_STATE_HOME": state}
            t = self.login(server, environment=environment)
            t.click(4, 4)
            self.wait(t, "Mensagem 0003")
            t.click(2, 13)
            self.wait(t, "Bia")
            t.send("\x1bOB\n")
            self.wait(t, "Mensagem direta")
            until = time.monotonic() + 5
            while time.monotonic() < until:
                t.read(0.03)
                path = Path(state) / "papo-tui/read-cursors.json"
                if (
                    path.exists()
                    and len(json.loads(path.read_text(encoding="utf-8"))["contexts"][0]["messages"])
                    == 2
                ):
                    break
            self.assertTrue(path.exists())
            before = sum("/messages" in r[1] for r in server.requests)
            restarted = self.login(server, opened="DMs", environment=environment)
            restarted.read(0.3)
            # Neither tab carries a dot: Canais would show it in column 10 and
            # DMs, right after a Canais tab without one, in column 17.
            self.assertNotEqual(restarted.screen.buffer[2][10].data, UNREAD_DOT)
            self.assertNotEqual(restarted.screen.buffer[2][17].data, UNREAD_DOT)
            self.assertNotIn(UNREAD_DOT, restarted.screen.display[2][:25])
            self.assertNotEqual(restarted.screen.buffer[4][23].data, UNREAD_DOT)
            restarted.click(2, 13)
            self.wait(restarted, "Bia")
            self.assertNotEqual(restarted.screen.buffer[3][23].data, UNREAD_DOT)
            self.assertEqual(sum("/messages" in r[1] for r in server.requests), before + 1)

    def test_adjacent_buttons_keyboard_mouse_and_no_history_on_switch(self):
        with R8Mock() as server:
            t = self.login(server)
            t.send("\x1bOB\x1bOB\x1bOD")
            self.wait(t, "Foco: Canais")
            self.assertNotIn("← abas", t.screen.display[-2])
            t.send("\x1bOA")
            self.wait(t, "Foco: Canais")
            t.send("\x1bOD")
            self.wait(t, "Foco: Canais")
            t.send("\x1bOA")
            self.wait(t, "Foco: Canais/DMs")
            t.send("\x1bOA")
            self.wait(t, "Foco: Servidores")
            t.send("\t\x1bOC\n")
            self.wait(t, "Bia")
            self.assert_initial_history_only(server)
            t.click(2, 4)
            t.read(0.2)
            self.assertIn("Categoria", "\n".join(t.screen.display))
            t.click(2, 13)
            self.wait(t, "Bia")
            self.assert_initial_history_only(server)
            t.send("\x1bOB\x1bOD")
            self.wait(t, "Foco: DMs")
            t.send("\x1bOA")
            self.wait(t, "Foco: Canais/DMs")
            t.send("\x1bOB\n")
            self.wait(t, "Mensagem direta")
            t.send("rascunho DM\x1b")
            t.click(2, 4)
            self.wait(t, "Categoria")
            self.assertIn("rascunho DM", "\n".join(t.screen.display))
            self.assertIn("Mensagem direta", "\n".join(t.screen.display))

    def test_center_details_marks_only_selected_and_preferences_persist(self):
        with R8Mock(count=3) as server:
            t = self.login(server)
            t.send("\x04")
            self.wait(t, "Notificações")
            self.wait(t, "Aviso 0003")
            self.assertEqual(server.marked, [])
            t.send("\x1bOB\n")
            self.wait(t, "Detalhes da notificação")
            end = time.monotonic() + 4
            while not server.marked and time.monotonic() < end:
                t.read(0.03)
            self.assertEqual(server.marked, [[uuid(4002)]])
            t.send("\x1b\t\n")
            self.wait(t, "Preferências")
            t.send("\n\t\n")
            path = t.configuration.name + "/papo-tui/config.json"
            with open(path) as f:
                config = json.load(f)
            self.assertEqual(config["version"], 18)
            self.assertFalse(config["desktop_notifications"])
            self.assertFalse(config["notification_preview"])
            t.resize(14, 44)
            self.wait(t, "Preferências")
            t.send("\x1b\x1b")
            self.wait(t, "[Canais]")
            self.wait(t, "DMs")

    def test_member_drawer_replaces_dm_picker_and_includes_banned_members(self):
        with R8Mock() as server:
            t = self.login(server)
            t.send("\x15")
            self.wait(t, "Membros (3)")
            self.wait(t, "Bia")
            self.wait(t, "banido")
            t.send("/nenhum\n")
            self.wait(t, "Nenhum membro encontrado")
            t.send("/\x03bia\n")
            self.wait(t, "Membros (1)")
            t.send("m")
            self.wait(t, "Ver perfil")
            row = next(i for i, line in enumerate(t.screen.display) if "Ver perfil" in line)
            t.click(row + 1, t.screen.display[row].index("Ver perfil") + 1)
            self.wait(t, "Mensagem direta")
            self.assertEqual(server.opens, 1)
            t.send("\x15")
            self.wait(t, "Mensagem direta")
            self.assertNotIn("Membros (", "\n".join(t.screen.display))

    def test_details_survive_ephemeral_promotion_to_different_rest_id(self):
        from r8_mock import notification

        with R8Mock(count=0) as server:
            t = self.login(server)
            server.emit(
                dict(
                    type="new_notification",
                    id=uuid(9000),
                    user_id=AUTHOR,
                    message_id=uuid(5001),
                    message_content="Aviso em promoção",
                )
            )
            # The event has no server record yet: the center lists nothing,
            # and its details open from the record once it exists.
            t.send("\x04")
            self.wait(t, "Nenhuma notificação disponível.")
            self.assertNotIn("Aviso em promoção", "\n".join(t.screen.display))
            self.assertEqual(server.marked, [])
            row = notification(1)
            row["message_content"] = "Aviso confirmado"
            server.notifications = [row]
            t.send("\x12")
            self.wait(t, "Aviso confirmado")
            t.send("\n")
            self.wait(t, "Detalhes da notificação")
            t.read(0.3)
            self.assertEqual(server.marked, [[uuid(4001)]])
            self.assertNotIn("Notificação indisponível", "\n".join(t.screen.display))

    def test_disconnect_notice_only_in_footer_and_priority_at_minimum_width(self):
        with R8Mock() as server:
            t = self.login(server)
            self.wait(t, "Tempo real conectado")
            t.resize(14, 44)
            server.revoked = False
            route = server.api_handler

            def disconnected(method, path, body):
                if method == "GET" and path.endswith("/ws"):
                    return 503, None
                return route(method, path, body)

            # Keep the fixture offline through the assertion: an immediate
            # successful reconnect can replace the transient footer notice.
            server.api_handler = disconnected
            server.disconnect()
            self.wait(t, "Desconectado")
            self.assertIn("Desconectado", t.screen.display[-2])
            self.assertNotIn("Desconectado", "\n".join(t.screen.display[:-2]))

    def test_inactive_instance_events_and_identical_ids_are_isolated(self):
        with R8Mock() as first, R8Mock() as second:
            first.name = "Primeiro"
            second.name = "Segundo"
            second.session_cookie = "other-instance-fixture"
            first.notifications[0]["message_content"] = (
                "Aviso primeiro servidor @mention(<@" + uuid(1) + ">)"
            )
            second.notifications[0]["message_content"] = (
                "Aviso segundo servidor @mention(<@" + AUTHOR + ">)"
            )
            t = self.login(first, environment={"KITTY_WINDOW_ID": "badge-fixture"})
            t.click(0, 70)
            self.wait(t, "URL do servidor")
            t.send(second.url + "\tjosé\tSynthetic!123\n")
            self.wait(t, "Segundo")
            self.wait(t, "Categoria")
            self.assertIn("Primeiro 1", t.screen.display[0])
            self.assertIn("Segundo 0", t.screen.display[0])
            from r8_mock import notification

            newest = notification(2)
            newest["message_content"] = "Novidade no servidor inativo @mention(<@" + uuid(1) + ">)"
            first.notifications.append(newest)
            first.emit(
                dict(
                    type="new_notification",
                    id=newest["id"],
                    user_id=AUTHOR,
                    message_id=newest["message_id"],
                    message_content=newest["message_content"],
                )
            )
            t.read(0.5)
            self.assertIn("Primeiro 2", t.screen.display[0])
            self.assertIn("Segundo 0", t.screen.display[0])
            t.send("\x04")
            self.wait(t, "Aviso segundo servidor")
            self.assertNotIn("Aviso primeiro servidor", "\n".join(t.screen.display))
            t.send("\n")
            self.wait(t, "Detalhes da notificação")
            t.read(0.2)
            self.assertEqual(second.marked, [[uuid(4001)]])
            self.assertEqual(first.marked, [])
            t.send("\x1b\x1b")
            self.assertIn("Primeiro 2", t.screen.display[0])
            t.click(0, 4)
            self.wait(t, "Foco: Servidores")
            t.send("\x04")
            self.wait(t, "Novidade no servidor inativo")
            self.assertNotIn("Aviso segundo servidor", "\n".join(t.screen.display))
            # Returning to the first tab reopens its cached # geral: a
            # notification alone does not change the conversation.
            self.assertEqual(sum("/messages" in r[1] for r in first.requests), 1)

    def test_presence_and_typing_in_dm_follow_snapshot_and_expire(self):
        with R8Mock(count=0) as server:
            t = self.login(server)
            t.click(2, 13)
            self.wait(t, "Bia")
            t.click(3, 4)
            self.wait(t, "Mensagem direta")
            server.emit(dict(type="presence_sync", members=[dict(user_id=AUTHOR, status="online")]))
            self.wait(t, "online")
            server.emit(dict(type="typing", channel_id=DM, user_id=AUTHOR, is_typing=True))
            self.wait(t, "Bia está digitando")
            t.send("atividade real")
            t.read(0.2)
            self.assertTrue(
                any(
                    e.get("type") == "typing" and e.get("channel_id") == DM
                    for e in server.ws_messages
                )
            )
            self.assertLessEqual(sum(e.get("type") == "typing" for e in server.ws_messages), 1)
            server.emit(dict(type="presence_update", user_id=AUTHOR, status="offline"))

            def header_status():
                display = t.screen.display
                row = next(i for i, line in enumerate(display) if "DM com Bia" in line)
                return display[row + 1][26:]

            # Wait for the header, which
            # shows the live presence that also ends the typing indicator.
            end = time.monotonic() + 7
            while "offline" not in header_status() and time.monotonic() < end:
                t.read(0.03)
            self.assertIn("offline", header_status())
            # The same frame clears the indicator; allow for the rest of it to
            # arrive, far below the 6 s expiry that would also clear it.
            end = time.monotonic() + 1
            while "está digitando" in "\n".join(t.screen.display) and time.monotonic() < end:
                t.read(0.03)
            self.assertNotIn("está digitando", "\n".join(t.screen.display))

    def test_dm_badge_counts_unread_messages_and_ignores_own_and_repeated_ones(self):
        with R8Mock(count=0) as server:
            t = self.login(server)
            t.click(2, 13)
            self.wait(t, "Bia")

            def entry():
                return next(line[:26] for line in t.screen.display if "Bia" in line[:26])

            def shows(text):
                end = time.monotonic() + 5
                while text not in entry() and time.monotonic() < end:
                    t.read(0.03)
                self.assertIn(text, entry())

            # The server counts two; the row is only the name and that badge.
            shows("❷")
            self.assertNotIn("·", entry())
            self.assertNotIn("(2)", entry())
            self.assertNotIn("online", entry())
            later = dict(
                server.message(60),
                id=uuid(6060),
                channel_id=DM,
                author_id=AUTHOR,
                content="Outra",
                created_at="2026-10-12T12:00:05.000000Z",
            )
            server.emit(dict(later, type="message"))
            shows("❸")
            # A repeated delivery of the same message counts once.
            server.emit(dict(later, type="message"))
            t.read(0.5)
            self.assertIn("❸", entry())
            # Your own message ends the unread state, as reading would.
            own = dict(
                later,
                id=uuid(6061),
                author_id=uuid(1),
                content="Resposta",
                created_at="2026-10-12T12:00:06.000000Z",
            )
            server.emit(dict(own, type="message"))
            end = time.monotonic() + 5
            while any(c in entry() for c in UNREAD_DOT + "❶❷❸❹") and time.monotonic() < end:
                t.read(0.03)
            self.assertFalse(any(c in entry() for c in UNREAD_DOT + "❶❷❸❹"), entry())
            self.assertEqual(server.read_calls, 0)

    def open_other_with_new_message(self, server, t):
        fresh = dict(
            server.message(9),
            id=uuid(7777),
            channel_id=OTHER,
            author_id=AUTHOR,
            content="Nova no outro",
            created_at="2026-10-12T12:00:09.000000Z",
        )
        rows = server.other_rows
        server.other_rows = lambda: rows() + [fresh]
        server.emit(dict(fresh, type="message"))
        self.wait(t, "[Comunidade ")
        row = next(i for i, line in enumerate(t.screen.display) if "outro" in line[:25])
        t.click(row, 4)
        self.wait(t, "Nova no outro")
        self.wait(t, "[Comunidade]")

    def test_server_tab_clears_after_reading_and_ignores_unlisted_channels(self):
        with R8Mock(count=0) as server:
            server.dms[0].update(last_read_message=server.dm_messages[0]["id"], unread_count=0)
            t = self.login(server)
            self.wait(t, "Mensagem")
            t.send("\x1b[I")  # The terminal reports focus.
            self.assertTrue(t.screen.display[0].startswith("[Comunidade]"), t.screen.display[0])
            self.open_other_with_new_message(server, t)
            # A channel missing from the list cannot be opened, so its messages
            # must not light the server tab.
            server.emit(
                dict(
                    server.message(10),
                    type="message",
                    id=uuid(7778),
                    channel_id=uuid(9999),
                    author_id=AUTHOR,
                    content="Canal oculto",
                    created_at="2026-10-12T12:00:10.000000Z",
                )
            )
            server.emit(
                dict(
                    server.message(11),
                    type="message",
                    id=uuid(7779),
                    channel_id=OTHER,
                    author_id=AUTHOR,
                    content="Depois do oculto",
                    created_at="2026-10-12T12:00:11.000000Z",
                )
            )
            self.wait(t, "Depois do oculto")
            wait_for_screen(
                t,
                lambda: (OTHER, uuid(7779)) in server.channel_reads,
                "read of the message shown in the open channel",
            )
            self.wait(t, "[Comunidade]")
            # The dot clears once the read's answer is drawn, after the server receives it.
            wait_for_screen(
                t,
                lambda: UNREAD_DOT not in "\n".join(line[:25] for line in t.screen.display),
                "unread dot left after reading",
            )

    def test_read_seen_shortly_after_input_survives_the_read_pause(self):
        """Without focus reports, a message counts as seen for 2 s after input.
        One seen then is still read once the pause between reads ends later."""
        with R8Mock(count=0) as server:
            server.dms[0].update(last_read_message=server.dm_messages[0]["id"], unread_count=0)
            t = self.login(server)
            self.wait(t, "Mensagem")
            clicked = time.monotonic()
            self.open_other_with_new_message(server, t)
            server.emit(
                dict(
                    server.message(11),
                    type="message",
                    id=uuid(7779),
                    channel_id=OTHER,
                    author_id=AUTHOR,
                    content="Visto a tempo",
                    created_at="2026-10-12T12:00:11.000000Z",
                )
            )
            self.wait(t, "Visto a tempo")
            if time.monotonic() - clicked > 1.5:
                self.skipTest("the message arrived after the input window")
            wait_for_screen(
                t,
                lambda: (OTHER, uuid(7779)) in server.channel_reads,
                "read of the message seen inside the input window",
            )
            self.wait(t, "[Comunidade]")


if __name__ == "__main__":
    test_main(1, verbosity=2)
