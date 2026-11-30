"""Configurações do servidor through the real TUI and synthetic REST."""

from test_context import main as test_main

import base64
import os
import re
import tempfile
import time
import unittest
from pathlib import Path

from wcwidth import wcswidth

from history_mock import OTHER, uuid
from server_admin_mock import (
    EMOJI,
    ME,
    MODERATOR,
    OTHER_OWNER,
    PIXEL,
    TOKEN,
    WEBHOOK,
    ServerAdminMock,
)
from terminal_support import HORIZONTAL, Terminal
import terminal_interactions as interactions

UP, DOWN, RIGHT, LEFT = "\x1bOA", "\x1bOB", "\x1bOC", "\x1bOD"
TITLE = "Configurações do servidor ·"
TABS = ("Visão geral", "Cargos", "Canais", "Emojis", "Webhooks", "Membros", "Auditoria")


class ServerSettings(unittest.TestCase):
    screen = interactions.MessageInteractions.screen
    settled = interactions.MessageInteractions.settled
    click = interactions.MessageInteractions.click
    resize = interactions.MessageInteractions.resize

    def wait(self, terminal, text, seconds=8):
        self.settled(terminal, lambda: text in self.screen(terminal), seconds=seconds)

    def login(self, server):
        """Signs in and switches to Ultralight."""
        t = Terminal()
        self.addCleanup(t.close)
        t.resize(30, 100)
        t.send(server.url + "\tjosé\tSynthetic!123\n")
        self.wait(t, "Conversar em #geral")
        t.send("\x13")
        self.wait(t, "Seu perfil em")
        t.send(RIGHT + "\t" + DOWN * 2 + "\n\t\n")
        self.settled(t, lambda: "Seu perfil em" not in self.screen(t))
        self.wait(t, "Conversar em #geral")
        return t

    def open(self, server):
        """Signs in and opens the server's settings from the server tab menu."""
        t = self.login(server)
        deadline = time.monotonic() + 8
        while "Foco: Servidores" not in self.screen(t) and time.monotonic() < deadline:
            t.send(UP)
            t.read(0.1)
        self.wait(t, "Foco: Servidores")
        t.send("m")
        self.wait(t, "Configurações do servidor")
        t.send("\n")
        self.wait(t, TITLE)
        self.loaded(t)
        return t

    def loaded(self, terminal):
        """Waits for the tab's data: until then a notice sits above its form, which moves up a
        row when the data arrives, away from where a click was aimed."""
        self.settled(
            terminal,
            lambda: not re.search("Carregando(?! imagem)", self.screen(terminal)),
            seconds=8,
        )

    def tabs(self, terminal):
        row = next(line for line in terminal.screen.display if "<" in line and ">" in line)
        return [tab for tab in TABS if tab in row]

    def tab(self, terminal, name):
        self.click(terminal, name)
        self.wait(terminal, f"< {name} >")
        self.loaded(terminal)

    def calls(self, server, method, prefix, count, seconds=6):
        def found():
            return [c for c in server.admin_calls if c[0] == method and c[1].startswith(prefix)]

        deadline = time.monotonic() + seconds
        while len(found()) < count and time.monotonic() < deadline:
            time.sleep(0.03)
        self.assertEqual(len(found()), count, server.admin_calls)
        return found()

    def type_in(self, terminal, label, text):
        """Focuses the text field after label, clears it and types text."""
        self.click(terminal, label + ":")
        terminal.send("\x03" + text)
        # In the field's own row: the same letters elsewhere, as in a listed name, would say
        # nothing about the typing, and what follows could act before it ends.
        self.settled(
            terminal,
            lambda: any(
                label + ":" in line and text in line.split(label + ":", 1)[1]
                for line in terminal.screen.display
            ),
            seconds=8,
        )

    def test_owner_sees_every_tab_and_renames_the_server(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.wait(t, "Comunidade")
            self.wait(t, "josé")
            self.assertEqual(self.tabs(t), list(TABS))
            self.type_in(t, "Nome", "Clube do Papo")
            t.send("\n")
            self.wait(t, "Servidor atualizado")
            ((_, _, body),) = self.calls(server, "PATCH", "/server", 1)
            self.assertEqual(body, {"name": "Clube do Papo"})
            # Over 32 characters is refused locally, before any request.
            self.type_in(t, "Nome", "x" * 33)
            t.send("\n")
            self.wait(t, "Nome com mais de 32 caracteres.")
            self.calls(server, "PATCH", "/server", 1)

    def test_the_save_shortcut_sends_the_form_and_its_button_marks_unsaved_changes(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.wait(t, "Comunidade")
            # The footer names the key; the button is plain while nothing changed.
            self.assertIn("Ctrl+S: salvar", self.screen(t))
            self.assertNotIn("Salvar alterações *", self.screen(t))
            self.type_in(t, "Nome", "Clube do Papo")
            self.wait(t, "Salvar alterações *")
            # From the text field, without Enter or a walk to the button.
            t.send("\x13")
            self.wait(t, "Servidor atualizado")
            ((_, _, body),) = self.calls(server, "PATCH", "/server", 1)
            self.assertEqual(body, {"name": "Clube do Papo"})
            self.settled(t, lambda: "Salvar alterações *" not in self.screen(t), seconds=8)
            self.tab(t, "Cargos")
            self.click(t, "Equipe")
            self.wait(t, "Editar cargo")
            self.assertIn("Ctrl+S: salvar", self.screen(t))
            self.assertNotIn("Salvar cargo *", self.screen(t))
            self.click(t, "[ ] Fixar mensagens")
            self.wait(t, "Salvar cargo *")
            self.calls(server, "PUT", "/roles/", 0)
            t.send("\x13")
            self.wait(t, "Cargo salvo")
            ((_, _, body),) = self.calls(server, "PUT", "/roles/", 1)
            self.assertTrue(body["permissions"]["pin_message"])
            self.settled(t, lambda: "Salvar cargo *" not in self.screen(t), seconds=8)
            # Tabs with nothing to save show no key, and the key does nothing there.
            self.tab(t, "Membros")
            self.assertNotIn("Ctrl+S: salvar", self.screen(t))
            t.send("\x13")
            t.read(0.3)
            self.assertIn(TITLE, self.screen(t))
            self.assertEqual(len([c for c in server.admin_calls if c[0] in ("PUT", "PATCH")]), 2)

    def test_making_the_server_private_requires_a_password_that_is_never_shown(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.click(t, "Público >")
            self.wait(t, "< Privado >")
            self.click(t, "Salvar alterações")
            self.wait(t, "Informe a senha do servidor para torná-lo privado.")
            self.type_in_secret(t, "Senha", "Segredo!42")
            self.click(t, "Salvar alterações")
            self.wait(t, "Servidor atualizado")
            ((_, _, body),) = self.calls(server, "PATCH", "/server", 1)
            self.assertEqual(body, {"public": False, "password": "Segredo!42"})
            self.assertNotIn(b"Segredo!42", t.output)
            # Back on the server copy, private servers offer an optional new password.
            self.wait(t, "Nova senha:")

    def type_in_secret(self, terminal, label, text):
        self.click(terminal, label + ":")
        terminal.send(text)
        self.settled(terminal, lambda: "*" * len(text) in self.screen(terminal))

    def test_tabs_follow_the_account_permissions(self):
        with ServerAdminMock() as server:
            server.set_owner(OTHER_OWNER)
            t = self.open(server)
            # Adding emojis needs no permission; every other tab is hidden.
            self.wait(t, "< Emojis >")
            self.assertEqual(self.tabs(t), ["Emojis"])
            t.send("\x1b")
            self.settled(t, lambda: TITLE not in self.screen(t))
        with ServerAdminMock() as server:
            server.set_owner(OTHER_OWNER)
            server.give("manage_roles")
            t = self.open(server)
            self.wait(t, "< Cargos >")
            self.assertEqual(self.tabs(t), ["Cargos", "Emojis", "Membros"])
        with ServerAdminMock() as server:
            server.set_owner(OTHER_OWNER)
            server.give("manage_webhooks")
            t = self.open(server)
            self.wait(t, "< Emojis >")
            self.assertEqual(self.tabs(t), ["Emojis", "Webhooks"])

    def test_a_tab_closes_when_its_permission_is_removed(self):
        with ServerAdminMock() as server:
            server.set_owner(OTHER_OWNER)
            server.give("manage_channels")
            t = self.open(server)
            self.wait(t, "< Canais >")
            self.wait(t, "# geral")
            server.user_roles = []
            server.me()["roles"] = []
            server.emit({"type": "role_remove", "user_id": ME, "role_id": MODERATOR})
            self.wait(t, "Permissão removida; a aba foi fechada.")
            self.wait(t, "< Emojis >")
            self.assertEqual(self.tabs(t), ["Emojis"])

    def test_roles_are_created_edited_and_deleted(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Cargos")
            self.wait(t, "+ Novo cargo")
            self.type_in(t, "Nome", "Suporte")
            self.type_in(t, "Cor", "#12ab34")
            self.click(t, "[ ] Fixar mensagens")
            self.wait(t, "[x] Fixar mensagens")
            self.click(t, "[ ] Gerenciar webhooks")
            self.wait(t, "[x] Gerenciar webhooks")
            self.click(t, "Criar cargo")
            self.wait(t, "Cargo criado")
            ((_, _, body),) = self.calls(server, "POST", "/roles", 1)
            self.assertEqual(body["name"], "Suporte")
            self.assertEqual(body["color"], "#12ab34")
            self.assertTrue(body["permissions"]["pin_message"])
            self.assertTrue(body["permissions"]["manage_webhooks"])
            self.assertFalse(body["permissions"]["manage_server"])
            self.wait(t, "Suporte")
            # An invalid color never leaves the client.
            self.click(t, "Equipe")
            self.wait(t, "Editar cargo")
            self.type_in(t, "Cor", "vermelho")
            self.click(t, "Salvar cargo")
            self.wait(t, "Use uma cor no formato #RRGGBB")
            self.calls(server, "PUT", "/roles/", 0)
            self.type_in(t, "Nome", "Equipe técnica")
            self.type_in(t, "Cor", "#00FF00")
            self.click(t, "Salvar cargo")
            self.wait(t, "Cargo salvo")
            ((_, path, body),) = self.calls(server, "PUT", "/roles/", 1)
            self.assertEqual(body["name"], "Equipe técnica")
            # Deleting asks for a second press.
            self.click(t, "Equipe técnica")
            self.click(t, "Excluir cargo")
            self.wait(t, "Confirmar: Excluir cargo")
            self.calls(server, "DELETE", "/roles/", 0)
            self.click(t, "Confirmar: Excluir cargo")
            self.wait(t, "Cargo excluído")
            ((_, deleted, _),) = self.calls(server, "DELETE", "/roles/", 1)
            self.assertEqual(deleted, path)
            self.settled(t, lambda: "Equipe técnica" not in self.screen(t))

    def test_refused_and_unconfirmed_changes_are_never_repeated(self):
        with ServerAdminMock() as server:
            server.admin_status[("POST", "/roles")] = 409
            t = self.open(server)
            self.tab(t, "Cargos")
            self.type_in(t, "Nome", "Equipe")
            self.click(t, "Criar cargo")
            self.wait(t, "Já existe um cargo com esse nome")
            # The draft stays for a correction; remote text is sanitized.
            self.wait(t, "Nome:             Equipe")
            self.assertNotIn(b"\x1b]52;", t.output)
            server.admin_status[("POST", "/roles")] = "drop"
            self.type_in(t, "Nome", "Outro")
            self.click(t, "Criar cargo")
            self.wait(t, "Alteração não confirmada; confira antes de repetir")
            time.sleep(1)
            self.calls(server, "POST", "/roles", 2)

    def right_click(self, terminal, text):
        self.wait(terminal, text)
        row = next(i for i, line in enumerate(terminal.screen.display) if text in line)
        column = terminal.screen.display[row].index(text) + 1
        terminal.send(f"\x1b[<2;{column + 1};{row + 1}M\x1b[<2;{column + 1};{row + 1}m")

    def test_channel_menu_opens_the_channel_in_server_settings(self):
        with ServerAdminMock() as server:
            t = self.login(server)
            self.right_click(t, "# outro")
            self.wait(t, "Configurar canal…")
            self.click(t, "Configurar canal…")
            self.wait(t, TITLE)
            self.wait(t, "< Canais >")
            self.wait(t, "Editar canal")
            self.wait(t, "Nome:             outro")
            # The form has the focus: typing edits the channel's name.
            t.send("\x03avisos\n")
            self.wait(t, "Canal salvo")
            ((_, path, body),) = self.calls(server, "PUT", "/channels/", 1)
            self.assertEqual((path, body["name"]), (f"/channels/{OTHER}", "avisos"))
            # Voice channels list Abrir chat first; the option stays last.
            t.send("\x1b")
            self.settled(t, lambda: TITLE not in self.screen(t))
            self.right_click(t, "♪ voz")
            self.wait(t, "Configurar canal…")
            menu = [
                line for line in t.screen.display if "Abrir chat" in line or "Configurar" in line
            ]
            self.assertEqual(len(menu), 2)
            self.assertLess(
                self.screen(t).index("Abrir chat"), self.screen(t).index("Configurar canal…")
            )

    def test_channel_menu_offers_configuration_only_with_manage_channels(self):
        with ServerAdminMock() as server:
            server.set_owner(OTHER_OWNER)
            t = self.login(server)
            self.right_click(t, "# outro")
            self.wait(t, "Notificações…")
            t.read(0.3)
            self.assertNotIn("Configurar canal", self.screen(t))

    def test_channel_moves_wait_for_the_save_and_cross_categories(self):
        texts, games, chess = uuid(9), uuid(20), uuid(21)
        path = f"/channels/{OTHER}/change_position"

        def gone(text):
            self.settled(t, lambda: text not in self.screen(t), seconds=8)

        def listed():
            """The rows of the list pane, left of the form."""
            rows = (line[2:41].strip() for line in t.screen.display)
            return [row for row in rows if row.startswith(("# ", "♪ ", "── "))]

        def shows(*rows):
            self.settled(t, lambda: listed() == list(rows), seconds=8)

        def puts():
            return [c for c in server.admin_calls if c[0] == "PUT"]

        with ServerAdminMock() as server:
            # Textos (1): geral (2), outro (3), voz (4), by position alone, as
            # channels older than the category field. Jogos (5): xadrez (6), named.
            next(c for c in server.channels if c["id"] == texts)["name"] = "Textos"
            server.channels += [
                {"id": games, "name": "Jogos", "position": 5, "topic": None, "type": "category"},
                {
                    "id": chess,
                    "name": "xadrez",
                    "position": 6,
                    "topic": None,
                    "type": "text",
                    "parent_id": games,
                },
            ]
            t = self.open(server)
            self.tab(t, "Canais")
            shows("── Textos", "# geral", "# outro", "♪ voz", "── Jogos", "# xadrez")
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            self.wait(t, "< Textos >")
            # Nothing to save yet: the footer names the shortcut, the button is plain.
            self.assertIn("Ctrl+S: salvar", self.screen(t))
            self.assertNotIn("Salvar canal *", self.screen(t))
            # A category is chosen in the form: the list shows the channel at the
            # end of it and the button says there is something to save.
            self.click(t, "Textos >")
            self.wait(t, "< Jogos >")
            self.wait(t, "Salvar canal *")
            shows("── Textos", "# geral", "♪ voz", "── Jogos", "# xadrez", "# outro")
            gone("Mover para baixo")
            # Steps add up in the same draft. Above the first channel of a category
            # is the end of the one before.
            self.click(t, "Mover para cima")
            shows("── Textos", "# geral", "♪ voz", "── Jogos", "# outro", "# xadrez")
            self.click(t, "Mover para cima")
            shows("── Textos", "# geral", "♪ voz", "# outro", "── Jogos", "# xadrez")
            self.wait(t, "< Textos >")
            # Back where the server has it: nothing is left to save.
            self.click(t, "Mover para cima")
            shows("── Textos", "# geral", "# outro", "♪ voz", "── Jogos", "# xadrez")
            gone("Salvar canal *")
            self.assertEqual(puts(), [])
            # Ctrl+S sends the draft, in one request that names the category.
            self.click(t, "Textos >")
            self.wait(t, "< Jogos >")
            t.send("\x13")
            self.wait(t, "Canal movido")
            (*_, (_, _, body)) = self.calls(server, "PUT", path, 1)
            self.assertEqual(body, {"old_position": 3, "new_position": 6, "parent_id": games})
            gone("Salvar canal *")
            shows("── Textos", "# geral", "♪ voz", "── Jogos", "# xadrez", "# outro")
            # Two steps, one request: to the end of the category before.
            self.click(t, "Mover para cima")
            shows("── Textos", "# geral", "♪ voz", "── Jogos", "# outro", "# xadrez")
            self.click(t, "Mover para cima")
            self.wait(t, "< Textos >")
            self.click(t, "Salvar canal")
            (*_, (_, _, body)) = self.calls(server, "PUT", path, 2)
            self.assertEqual(body, {"old_position": 6, "new_position": 4, "parent_id": texts})
            gone("Salvar canal *")
            shows("── Textos", "# geral", "♪ voz", "# outro", "── Jogos", "# xadrez")
            # A new name and a new place are saved together: the name first, then
            # the move, out of every category and before the first one.
            self.type_in(t, "Nome", "avisos")
            self.click(t, "Textos >")
            self.wait(t, "< Jogos >")
            self.click(t, "Jogos >")
            self.wait(t, "< Sem categoria >")
            shows("# outro", "── Textos", "# geral", "♪ voz", "── Jogos", "# xadrez")
            self.click(t, "Salvar canal")
            (*_, (_, _, body)) = self.calls(server, "PUT", path, 3)
            self.assertEqual(body, {"old_position": 4, "new_position": 1, "parent_id": ""})
            sent = [(c[1], c[2]) for c in puts()]
            self.assertEqual(sent[-2], (f"/channels/{OTHER}", {"name": "avisos"}))
            self.assertEqual(sent[-1][0], path)
            shows("# avisos", "── Textos", "# geral", "♪ voz", "── Jogos", "# xadrez")
            gone("Salvar canal *")
            gone("Mover para cima")
            self.assertIn("< Sem categoria >", self.screen(t))
            # A move the server refuses stays in the form, still to be saved.
            server.admin_status[("PUT", path)] = 409
            self.click(t, "Mover para baixo")
            shows("── Textos", "# avisos", "# geral", "♪ voz", "── Jogos", "# xadrez")
            t.send("\x13")
            self.wait(t, "A ordem dos canais mudou")
            (*_, (_, _, body)) = self.calls(server, "PUT", path, 4)
            self.assertEqual(body, {"old_position": 1, "new_position": 2, "parent_id": texts})
            self.assertIn("Salvar canal *", self.screen(t))
            del server.admin_status[("PUT", path)]
            # A category moves past the nearest channel that follows the order,
            # which then belongs to it; it names no category itself.
            self.click(t, "── Jogos")
            gone("Tópico:")
            self.assertNotIn("Sem categoria", self.screen(t))
            self.assertNotIn("Salvar canal *", self.screen(t))
            self.click(t, "Mover para cima")
            shows("# avisos", "── Textos", "# geral", "── Jogos", "♪ voz", "# xadrez")
            self.wait(t, "Salvar canal *")
            self.assertEqual(len(puts()), 5)
            t.send("\x13")
            ((_, _, body),) = self.calls(server, "PUT", f"/channels/{games}/change_position", 1)
            self.assertEqual(body, {"old_position": 5, "new_position": 4})

    def test_a_move_saved_after_a_refused_rename_is_sent_once(self):
        rename, move = f"/channels/{OTHER}", f"/channels/{OTHER}/change_position"

        def sent(prefix):
            return [c for c in server.admin_calls if c[0] == "PUT" and c[1] == prefix]

        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Canais")
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            # A name and a place saved together: the server refuses the name, so
            # the move, which waits for it, is not sent.
            self.type_in(t, "Nome", "avisos")
            self.click(t, "Mover para cima")
            self.wait(t, "Salvar canal *")
            server.admin_status[("PUT", rename)] = 409
            self.click(t, "Salvar canal")
            self.settled(t, lambda: len(sent(rename)) == 1, seconds=8)
            del server.admin_status[("PUT", rename)]
            self.assertEqual(sent(move), [])
            # The name goes back to the server's: only the move is left, sent once.
            self.type_in(t, "Nome", "outro")
            self.click(t, "Salvar canal")
            self.wait(t, "Canal movido")
            t.read(1)
            self.assertEqual(len(sent(move)), 1, server.admin_calls)
            self.assertEqual(len(sent(rename)), 1)

    def test_alt_arrows_change_tabs_and_areas_and_keep_unsaved_forms(self):
        alt_left, alt_right, alt_up = "\x1b[1;3D", "\x1b[1;3C", "\x1b[1;3A"
        notice = "Alterações não salvas. Troque de aba de novo para descartá-las."
        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Canais")
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            # From a text field with nothing changed, Alt+→ goes to the next tab.
            self.click(t, "Nome:")
            t.send(alt_right)
            self.wait(t, "< Emojis >")
            t.send(alt_left)
            self.wait(t, "< Canais >")
            self.loaded(t)
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            # Typed text is not lost on the way: the first Alt+→ only warns.
            self.type_in(t, "Nome", "avisos")
            t.send(alt_right)
            self.wait(t, notice)
            self.assertIn("< Canais >", self.screen(t))
            self.assertIn("avisos", self.screen(t))
            t.send(alt_right)
            self.wait(t, "< Emojis >")
            # Alt+↑ steps from the form to the list and to the tabs, where ← changes the tab.
            self.tab(t, "Canais")
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            self.click(t, "Nome:")
            t.send(alt_up + alt_up)
            t.read(0.3)
            t.send("\x1bOD")
            self.wait(t, "< Cargos >")
            self.assertEqual([c for c in server.admin_calls if c[0] == "PUT"], [])

    def test_esc_asks_again_before_closing_a_form_with_changes(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Canais")
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            self.type_in(t, "Nome", "avisos")
            t.send("\x1b")
            self.wait(t, "Alterações não salvas. Esc de novo fecha sem salvar.")
            self.assertIn("Configurações do servidor", self.screen(t))
            t.send("\x1b")
            self.settled(t, lambda: "Configurações do servidor ·" not in self.screen(t))
            self.assertEqual([c for c in server.admin_calls if c[0] == "PUT"], [])

    def test_the_focus_stays_off_save_when_a_move_button_goes_away(self):
        def listed():
            rows = (line[2:41].strip() for line in t.screen.display)
            return [row for row in rows if row.startswith(("# ", "♪ ", "── "))]

        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Canais")
            start = listed()
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            # At the end of the list Mover para baixo goes away: the focus moves
            # to Mover para cima, before it, not to what took its place.
            self.click(t, "Mover para baixo")
            self.settled(t, lambda: listed()[-1] == "# outro")
            self.settled(t, lambda: "Mover para baixo" not in self.screen(t))
            t.send("\n")
            self.settled(t, lambda: listed() == start)
            self.assertEqual([c for c in server.admin_calls if c[0] == "PUT"], [])

    def test_page_keys_and_end_move_through_a_long_form(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Cargos")
            self.wait(t, "Criar cargo")
            self.click(t, "Nome:")
            # Half a form down from the name: past the permissions of this short
            # form to its last button, which Space presses; the name is missing.
            t.send("\x1b[6~")
            t.read(0.3)
            t.send(" ")
            self.wait(t, "Preencha o campo Nome.")
            # Home from the button goes back to the first field, where typing goes.
            t.send("\x1bOH")
            t.read(0.3)
            t.send("Abc")
            self.settled(
                t, lambda: any("Nome:" in line and "Abc" in line for line in t.screen.display)
            )
            self.assertEqual([c for c in server.admin_calls if c[0] == "POST"], [])

    def test_the_list_search_takes_editing_keys_and_pastes(self):
        def search(text):
            self.settled(t, lambda: f"Buscar: {text}▏" in self.screen(t))

        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Membros")
            t.send("\x1bOB")
            t.send("bia zed")
            search("bia zed")
            t.send("\x17")  # Ctrl+W: the last word goes.
            search("bia ")
            t.send("\x15")  # Ctrl+U: all of it.
            search("")
            # A paste joins its lines with spaces.
            t.send("\x1b[200~Bi\na\x1b[201~")
            search("Bi a")

    def test_a_topic_keeps_its_lines_and_is_sent_only_when_edited(self):
        path = f"/channels/{OTHER}"

        def puts():
            return [(c[1], c[2]) for c in server.admin_calls if c[0] == "PUT"]

        def row(text):
            return next(i for i, line in enumerate(t.screen.display) if text in line)

        with ServerAdminMock() as server:
            # Written in another app, which takes line breaks; the server does too.
            other = next(c for c in server.channels if c["id"] == OTHER)
            other["topic"] = "Primeira linha\nSegunda linha"
            t = self.open(server)
            self.tab(t, "Canais")
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            # The topic is a box of several rows: each line on its own row.
            self.wait(t, "Segunda linha")
            self.assertEqual(row("Segunda linha"), row("Primeira linha") + 1)
            self.assertIn("Tópico:", t.screen.display[row("Primeira linha")])
            self.assertNotIn("Salvar canal *", self.screen(t))
            # Saving something else leaves the topic alone: it is neither refused
            # for its line break nor sent.
            self.click(t, "Mover para cima")
            self.wait(t, "Salvar canal *")
            t.send("\x13")
            self.wait(t, "Canal movido")
            self.assertEqual([call[0] for call in puts()], [path + "/change_position"])
            self.type_in(t, "Nome", "avisos")
            t.send("\x13")
            self.wait(t, "Canal salvo")
            self.assertEqual(puts()[-1], (path, {"name": "avisos"}))
            self.assertNotIn("caracteres de controle", self.screen(t))
            self.settled(t, lambda: "Salvar canal *" not in self.screen(t), seconds=8)
            # A new line is typed with Ctrl+N; Enter saves, as in the other fields.
            self.click(t, "Tópico:")
            t.send("\x03Um\x0eDois")
            self.wait(t, "Dois")
            self.settled(t, lambda: row("Dois") == row("Tópico:") + 1, seconds=8)
            self.wait(t, "Salvar canal *")
            t.send("\n")
            self.settled(t, lambda: len(puts()) == 3, seconds=8)
            self.assertEqual(puts()[-1], (path, {"name": "avisos", "topic": "Um\nDois"}))
            self.assertEqual(other["topic"], "Um\nDois")

    def test_typing_a_colon_in_the_topic_offers_emoji(self):
        path = f"/channels/{OTHER}"

        def suggesting():
            return "Emojis ·" in self.screen(t)

        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Canais")
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            self.click(t, "Tópico:")
            # The closing colon of a whole name puts the emoji.
            t.send("\x03Hoje :+1:")
            self.wait(t, "Hoje 👍")
            self.settled(t, lambda: not suggesting())
            # A suggestion is taken with Tab, or with Enter, which here does not
            # save the form.
            t.send(" :")
            self.wait(t, "Emojis · mais usados")
            t.send("rocket")
            self.wait(t, "rocket")
            t.send("\n")
            self.settled(t, lambda: not suggesting())
            self.wait(t, "Hoje 👍 🚀")
            self.calls(server, "PUT", path, 0)
            self.wait(t, "Salvar canal *")
            # Esc closes the suggestions and leaves the window open.
            t.send(" :")
            self.wait(t, "Emojis · mais usados")
            t.send("\x1b")
            self.settled(t, lambda: not suggesting())
            self.assertIn(TITLE, self.screen(t))
            # The name of a channel is not text for emoji.
            self.click(t, "Nome:")
            t.send(":")
            t.read(0.4)
            self.assertFalse(suggesting())
            t.send("\x7f\x13")
            self.wait(t, "Canal salvo")
            ((_, _, body),) = self.calls(server, "PUT", path, 1)
            self.assertEqual(body, {"name": "outro", "topic": "Hoje 👍 🚀 :"})

    def test_channels_are_created_reordered_and_restricted_by_role(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Canais")
            self.wait(t, "── Categoria")
            self.type_in(t, "Nome", "avisos")
            self.click(t, "Texto >")
            self.wait(t, "< Voz >")
            self.type_in(t, "Tópico", "Só avisos")
            self.click(t, "Criar canal")
            self.wait(t, "Canal criado")
            ((_, _, body),) = self.calls(server, "POST", "/channels", 1)
            self.assertEqual(body, {"name": "avisos", "type": "voice", "topic": "Só avisos"})
            self.click(t, "# outro")
            self.wait(t, "Editar canal")
            # The move is sent by the save, not by the button that drafts it.
            self.click(t, "Mover para cima")
            self.wait(t, "Salvar canal *")
            self.calls(server, "PUT", f"/channels/{OTHER}/change_position", 0)
            self.click(t, "Salvar canal")
            self.wait(t, "Canal movido")
            ((_, path, body),) = self.calls(server, "PUT", f"/channels/{OTHER}/change_position", 1)
            # The category is always named, so the place does not depend on the order.
            self.assertEqual(body, {"old_position": 3, "new_position": 2, "parent_id": uuid(9)})
            self.settled(t, lambda: "Salvar canal *" not in self.screen(t), seconds=8)
            # A stale position is refused by the server and never retried.
            server.admin_status[("PUT", f"/channels/{OTHER}/change_position")] = 409
            self.click(t, "Mover para cima")
            self.wait(t, "Salvar canal *")
            self.click(t, "Salvar canal")
            self.wait(t, "A ordem dos canais mudou")
            self.calls(server, "PUT", f"/channels/{OTHER}/change_position", 2)
            self.click(t, "Vincular cargo")
            self.wait(t, "Permissões do canal salvas")
            ((_, path, body),) = self.calls(server, "PUT", f"/channels/{OTHER}/permissions/", 1)
            role = path.rsplit("/", 1)[-1]
            self.assertEqual(
                body["permissions"],
                {
                    "read_channel": True,
                    "send_messages": True,
                    "delete_messages": False,
                    "connect_voice": False,
                },
            )
            self.wait(t, "[x] Enviar mensagens")
            self.click(t, "[x] Enviar mensagens")
            self.wait(t, "[ ] Enviar mensagens")
            (_, _, body) = self.calls(server, "PUT", f"/channels/{OTHER}/permissions/", 2)[1]
            self.assertFalse(body["permissions"]["send_messages"])
            self.click(t, "Remover vínculo")
            self.click(t, "Confirmar: Remover vínculo")
            self.wait(t, "Vínculo do cargo removido")
            self.calls(server, "DELETE", f"/channels/{OTHER}/role/{role}", 1)

    def test_an_emoji_created_elsewhere_joins_the_emojis_tab(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Emojis")
            self.wait(t, ":festa:")
            reads = [c for c in server.requests if c[1].split("?")[0].endswith("/emojis")]
            created = dict(
                server.emojis[0], id=uuid(660), name="aceno", created_at="2026-10-20T10:00:00Z"
            )
            server.emojis.append(created)
            server.emit(
                {
                    "type": "emoji_created",
                    "emoji": {k: v for k, v in created.items() if k != "image_blob"},
                }
            )
            # The tab reads on from its last emoji, and the form stays as it was.
            self.wait(t, ":aceno:")
            later = [c for c in server.requests if c[1].split("?")[0].endswith("/emojis")]
            self.assertIn("last_id=" + server.emojis[0]["id"], later[-1][1])
            self.assertEqual(len(later), len(reads) + 1)
            self.assertNotIn("Evento ignorado", self.screen(t))
            self.assertIn(":festa:", self.screen(t))

    @unittest.skipIf(os.name == "nt", "Native Windows file dialogs cannot be driven through ConPTY")
    def test_emojis_are_added_from_a_file_and_deleted(self):
        with tempfile.TemporaryDirectory() as folder, ServerAdminMock() as server:
            image = Path(folder, "aceno.png")
            image.write_bytes(base64.b64decode(PIXEL))
            server.set_owner(OTHER_OWNER)
            t = self.open(server)
            self.wait(t, ":festa:")
            # Someone else's emoji without manage_server cannot be deleted.
            self.click(t, ":festa:")
            self.wait(t, "Só quem adicionou o emoji")
            # Ultralight shows no picture: the details follow the name directly.
            self.assertNotIn("Carregando imagem", self.screen(t))
            row = next(i for i, line in enumerate(t.screen.display) if "Formato:" in line)
            self.assertIn(":festa:", t.screen.display[row - 1])
            self.assertNotIn("Excluir emoji", self.screen(t))
            self.click(t, "+ Adicionar emoji")
            self.click(t, "Escolher imagem e enviar")
            self.wait(t, "Preencha o campo Nome.")
            self.type_in(t, "Nome", "aceno")
            self.click(t, "Escolher imagem e enviar")
            self.wait(t, "Escolher imagem")
            t.send("\x03" + str(image) + "\n")
            self.wait(t, "Emoji adicionado")
            ((_, _, body),) = self.calls(server, "POST", "/emojis", 1)
            self.assertEqual((body["name"], body["format"]), ("aceno", "PNG"))
            self.wait(t, ":aceno:")
            self.click(t, ":aceno:")
            self.click(t, "Excluir emoji")
            self.click(t, "Confirmar: Excluir emoji")
            self.wait(t, "Emoji excluído")
            self.calls(server, "DELETE", "/emojis/", 1)
            self.settled(t, lambda: ":aceno:" not in self.screen(t))
            self.assertNotIn(f"/emojis/{EMOJI}", [c[1] for c in server.admin_calls])

    def type_unseen(self, terminal, label, text):
        """Types text that is longer than its field shows, so it cannot be waited for."""
        self.click(terminal, label + ":")
        terminal.send("\x03" + text)
        terminal.read(0.4)

    def refused_field(self, terminal, label):
        """Row of the field called label: the cursor sits in it and a border surrounds it."""
        row = next(i for i, line in enumerate(terminal.screen.display) if label + ":" in line)
        # The notice and the cursor belong to one frame, but may be read between its parts.
        self.settled(terminal, lambda: terminal.screen.cursor.y == row, seconds=4)
        for edge in (row - 1, row + 1):
            self.assertIn(
                HORIZONTAL * 4, terminal.screen.display[edge], "No border around the input"
            )
        return row

    def border_gone(self, terminal, label):
        """The field called label no longer has its border, once the text there changed."""

        def gone():
            rows = [i for i, line in enumerate(terminal.screen.display) if label + ":" in line]
            return rows and all(
                HORIZONTAL * 4 not in terminal.screen.display[edge]
                for edge in (rows[0] - 1, rows[0] + 1)
            )

        self.settled(terminal, gone)

    def test_a_refused_text_field_gets_a_border_takes_the_cursor_and_is_named(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            # Each form names the field to fill and moves the cursor into it.
            cases = (
                ("Cargos", None, "Criar cargo", "Nome"),
                ("Canais", "+ Novo canal", "Criar canal", "Nome"),
                ("Emojis", "+ Adicionar emoji", "Escolher imagem e enviar", "Nome"),
                ("Webhooks", "+ Novo webhook", "Criar webhook", "Nome"),
            )
            left = None

            def leave(tab):
                """A form with text typed in it asks for the same tab again."""
                self.click(t, tab)
                self.wait(t, "Alterações não salvas. Troque de aba de novo para descartá-las.")
                self.assertNotIn(f"< {tab} >", self.screen(t))
                self.tab(t, tab)

            for tab, new, button, label in cases:
                with self.subTest(tab=tab):
                    if left in ("Cargos", "Canais"):
                        leave(tab)
                    else:
                        self.tab(t, tab)
                    left = tab
                    if new:
                        self.click(t, new)
                    self.click(t, button)
                    self.wait(t, f"Preencha o campo {label}.")
                    # The click is followed by the button's release and by pointer motion:
                    # none of them may take the notice away.
                    t.send("\x1b[<0;5;5m\x1b[<35;6;6M\x1b[<35;7;7M")
                    t.read(0.4)
                    self.assertIn(f"Preencha o campo {label}.", self.screen(t))
                    self.refused_field(t, label)
                    # Typing goes to the field, and the border goes away with the first character.
                    t.send("Z")
                    self.settled(
                        t,
                        lambda: any(
                            f"{label}:" in line and "Z" in line for line in t.screen.display
                        ),
                    )
                    self.border_gone(t, label)
                    # The notice is erased in its own redraw, after the border's.
                    self.settled(t, lambda: "Preencha o campo" not in self.screen(t))
            # A name made of spaces counts as missing, and other refusals flag their field too.
            self.tab(t, "Cargos")
            self.type_in(t, "Nome", "Suporte")
            self.type_in(t, "Cor", "vermelho")
            self.click(t, "Criar cargo")
            self.wait(t, "Use uma cor no formato #RRGGBB")
            self.refused_field(t, "Cor")
            leave("Visão geral")
            self.click(t, "Nome:")
            t.send("\x03   ")
            self.click(t, "Salvar alterações")
            self.wait(t, "Preencha o campo Nome.")
            self.refused_field(t, "Nome")
            self.calls(server, "PATCH", "/server", 0)

    def test_the_server_password_field_is_flagged_when_it_is_required(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.click(t, "Público >")
            self.wait(t, "< Privado >")
            self.click(t, "Salvar alterações")
            self.wait(t, "Informe a senha do servidor para torná-lo privado.")
            self.refused_field(t, "Senha")
            self.calls(server, "PATCH", "/server", 0)

    def webhooks(self, server):
        t = self.open(server)
        # The tab is clicked where the resized window shows it, once that is drawn.
        self.resize(t, 50, 110)
        self.tab(t, "Webhooks")

        def form_in_place():
            # While the list loads, a notice sits above the new webhook's form, which moves up
            # a row when the list arrives. That redraw can be seen half done, with the listed
            # webhook beside rows of the old layout; a click on a field then misses it. The
            # form is in place once its channel shares the webhook's row and its name follows.
            rows = t.screen.display
            row = next((i for i, line in enumerate(rows) if "Robô de deploy" in line), None)
            return row is not None and "< #geral >" in rows[row] and "Nome:" in rows[row + 1]

        self.settled(t, form_in_place, seconds=8)
        return t

    def test_two_clicks_read_at_once_are_both_acted_on(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Canais")
            self.wait(t, "< Texto >")
            row = next(i for i, line in enumerate(t.screen.display) if "< Texto >" in line)
            column = wcswidth(t.screen.display[row][: t.screen.display[row].index("Texto")]) + 1
            click = f"\x1b[<0;{column + 1};{row + 1}M\x1b[<0;{column + 1};{row + 1}m"
            # A slow terminal, or the program while busy, gets both clicks in one read. Each
            # moves the type on; the second used to be discarded with the first one's release.
            t.send(click + click)
            self.wait(t, "< Categoria >")

    def test_an_untouched_webhook_form_is_not_drawn_without_end(self):
        with ServerAdminMock() as server:
            t = self.webhooks(server)
            # Late answers, such as the names of who created the webhooks, still draw it.
            t.read(1)
            written = len(t.output)
            t.read(2)
            # Filling the form used to count as a change to its data, which filled and drew it
            # again without pause: over 100 kB each second on a POSIX terminal.
            self.assertLess(len(t.output) - written, 20000)

    def test_a_webhook_is_created_and_its_token_is_shown_only_while_its_form_is_open(self):
        with ServerAdminMock() as server:
            t = self.webhooks(server)
            # The list names each webhook by its nickname and its channel.
            self.wait(t, "#geral")
            self.wait(t, "+ Novo webhook")
            self.wait(t, "< #geral >")
            # Categories take no webhook: clicking the label steps back through the
            # other channels only, wrapping around.
            for expected in ("#voz", "#outro", "#geral", "#voz", "#outro"):
                self.click(t, "Canal:")
                self.wait(t, f"< {expected} >")
                self.assertNotIn("Categoria >", self.screen(t))
            self.type_unseen(t, "Nome", "x" * 81)
            self.click(t, "Criar webhook")
            self.wait(t, "Nome com mais de 80 caracteres.")
            self.calls(server, "POST", "/webhooks", 0)
            self.type_in(t, "Nome", "Build")
            self.click(t, "Criar webhook")
            self.wait(t, "Webhook criado")
            ((_, _, body),) = self.calls(server, "POST", "/webhooks", 1)
            self.assertEqual(set(body), {"channel_id", "name"})
            self.assertEqual((body["name"], body["channel_id"]), ("Build", OTHER))
            # The new webhook opens with its address and token, which are shown once.
            self.wait(t, "Token de acesso")
            self.wait(t, TOKEN[:30])
            self.wait(t, "/messages")
            self.assertIn("/webhooks/", self.screen(t))
            self.click(t, "Copiar token")
            self.wait(t, "Token copiado.")
            self.settled(t, lambda: TOKEN in t.copies())
            # Looking at another webhook drops the token for good.
            self.click(t, "Robô de deploy")
            self.wait(t, "Salvar apelido")
            self.settled(t, lambda: TOKEN[:30] not in self.screen(t))
            self.click(t, "Build")
            self.wait(t, "Salvar apelido")
            self.assertNotIn("Token de acesso", self.screen(t))
            self.assertNotIn(TOKEN[:30], self.screen(t))
            # Only the list and the first answer ever carried it.
            self.assertEqual(sum(TOKEN in str(c) for c in server.admin_calls), 0)
            self.calls(server, "GET", "/webhooks", 2)

    @unittest.skipIf(os.name == "nt", "Native Windows file dialogs cannot be driven through ConPTY")
    def test_nickname_avatar_and_revocation_of_a_webhook(self):
        with tempfile.TemporaryDirectory() as folder, ServerAdminMock() as server:
            image = Path(folder, "robo.png")
            image.write_bytes(base64.b64decode(PIXEL))
            t = self.webhooks(server)
            self.click(t, "Robô de deploy")
            self.wait(t, "Salvar apelido")
            self.wait(t, "Apelido:")
            self.type_in(t, "Apelido", "Bot do deploy")
            t.send("\n")
            self.wait(t, "Apelido do webhook salvo")
            ((_, path, body),) = self.calls(server, "PATCH", "/webhooks/", 1)
            self.assertEqual(
                (path, body), (f"/webhooks/{WEBHOOK}", {"display_name": "Bot do deploy"})
            )
            # The form keeps its place while the list is read again.
            self.wait(t, "Salvar apelido")
            self.wait(t, "Bot do deploy")
            self.type_unseen(t, "Apelido", "y" * 101)
            t.send("\n")
            self.wait(t, "Apelido com mais de 100 caracteres.")
            self.calls(server, "PATCH", "/webhooks/", 1)
            # An empty nickname returns to the webhook's name.
            self.click(t, "Apelido:")
            t.send("\x03\n")
            ((_, _, _), (_, _, body)) = self.calls(server, "PATCH", "/webhooks/", 2)
            self.assertEqual(body, {"display_name": ""})
            self.click(t, "Escolher avatar e enviar")
            self.wait(t, "Escolher imagem")
            t.send("\x03" + str(image) + "\n")
            self.wait(t, "Avatar do webhook atualizado")
            (_, _, (_, _, avatar)) = self.calls(server, "PATCH", "/webhooks/", 3)
            self.assertEqual(avatar["avatar_format"], "png")
            self.assertEqual(base64.b64decode(avatar["avatar"])[:4], b"\x89PNG")
            self.click(t, "Remover avatar")
            self.click(t, "Confirmar: Remover avatar")
            self.wait(t, "Avatar do webhook removido")
            self.assertEqual(self.calls(server, "PATCH", "/webhooks/", 4)[3][2], {"avatar": ""})
            # Revoking asks for a second press and then leaves the list.
            self.click(t, "Revogar webhook")
            self.wait(t, "Confirmar: Revogar webhook")
            self.calls(server, "DELETE", "/webhooks/", 0)
            self.click(t, "Confirmar: Revogar webhook")
            self.wait(t, "Webhook revogado")
            ((_, deleted, _),) = self.calls(server, "DELETE", "/webhooks/", 1)
            self.assertEqual(deleted, f"/webhooks/{WEBHOOK}")
            self.settled(t, lambda: "Deploys" not in self.screen(t))

    def test_refused_webhook_changes_keep_the_draft_and_are_never_repeated(self):
        with ServerAdminMock() as server:
            server.set_owner(OTHER_OWNER)
            server.give("manage_webhooks")
            t = self.webhooks(server)
            server.admin_status[("POST", "/webhooks")] = 403
            self.type_in(t, "Nome", "Build")
            self.click(t, "Criar webhook")
            self.wait(t, "Sem permissão para esta ação")
            self.wait(t, "Nome:             Build")
            self.assertNotIn(b"\x1b]52;", t.output)
            server.admin_status[("POST", "/webhooks")] = 400
            self.click(t, "Criar webhook")
            self.wait(t, "O servidor recusou a alteração")
            server.admin_status[("POST", "/webhooks")] = "drop"
            self.click(t, "Criar webhook")
            self.wait(t, "Alteração não confirmada; confira antes de repetir")
            time.sleep(1)
            self.calls(server, "POST", "/webhooks", 3)
            # An answer without a token still created the webhook: it must be revoked.
            server.admin_status.clear()
            original = server.apply_webhook

            def without_token(method, resource, body):
                status, answer = original(method, resource, body)
                if method == "POST":
                    answer.pop("token")
                return status, answer

            server.apply_webhook = without_token
            self.click(t, "Criar webhook")
            self.wait(t, "revogue-o e crie outro")
            self.wait(t, "O servidor não enviou o token deste webhook")

    def test_members_get_roles_and_are_banned(self):
        with ServerAdminMock() as server:
            t = self.open(server)
            self.tab(t, "Membros")
            self.wait(t, "@alice")
            t.send("\t")  # From the tabs to the list: typing filters it.
            t.send("car")
            self.wait(t, "Buscar: car")
            self.settled(t, lambda: "@alice" not in self.screen(t))
            self.click(t, "Carol")
            self.wait(t, "[x] Equipe")
            self.click(t, "[ ] Comunidade")
            self.wait(t, "Cargo atribuído")
            ((_, path, body),) = self.calls(server, "POST", f"/users/{uuid(5)}/roles", 1)
            self.assertEqual(body["role_id"], server.roles[1]["id"])
            self.wait(t, "[x] Comunidade")
            self.click(t, "[x] Equipe")
            self.wait(t, "Cargo removido do membro")
            self.calls(server, "DELETE", f"/users/{uuid(5)}/roles/", 1)
            self.click(t, "Banir")
            self.click(t, "Confirmar: Banir")
            self.wait(t, "Membro banido")
            self.assertEqual(server.member_calls[-1][1:3], (uuid(5), "ban"))
            self.wait(t, "Desbanir")
            self.click(t, "Gerar link de redefinição de senha")
            self.click(t, "Confirmar: Gerar link")
            self.wait(t, "passwordchange/synthetic-")

    def audit(self, server):
        t = self.open(server)
        self.tab(t, "Auditoria")
        self.wait(t, "▾ Filtros")
        self.wait(t, "role.create")
        self.wait(t, "Aplicar filtros")
        return t

    def audit_reads(self, server):
        return [c[1] for c in server.admin_calls if c[0] == "GET" and "audit-logs" in c[1]]

    def audit_read(self, server, expected, seconds=6):
        """The label changes before the request reaches the server: wait for it."""
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline and not any(
            expected(path) if callable(expected) else path == expected
            for path in self.audit_reads(server)
        ):
            time.sleep(0.03)
        self.assertTrue(
            any(
                expected(path) if callable(expected) else path == expected
                for path in self.audit_reads(server)
            ),
            self.audit_reads(server),
        )

    def test_the_audit_log_pages_and_shows_event_details(self):
        with ServerAdminMock() as server:
            t = self.audit(server)
            self.audit_read(server, "/papo/admin/audit-logs?order=desc")
            t.send("\t")  # The list; Page Down reaches its last row.
            for _ in range(12):
                t.send("\x1b[6~")
                t.read(0.05)
            self.wait(t, "Carregar mais…")
            t.send("\n")
            page = self.calls(server, "GET", "/papo/admin/audit-logs?order=desc&since=", 1)
            self.assertIn("last_id=", page[0][1])
            # Remote metadata is shown as text; its control sequence is not.
            self.click(t, "user.ban")
            self.wait(t, "Membro afetado")
            self.wait(t, '"note":')
            self.assertNotIn(b"\x1b]52;", t.output)

    def test_audit_filters_by_entity_action_and_author(self):
        with ServerAdminMock() as server:
            t = self.audit(server)
            self.click(t, "Todas >")  # Entidade, the first option.
            self.wait(t, "< Usuários >")
            self.click(t, "Aplicar filtros")
            self.wait(t, "▾ Filtros (1 ativo)")
            self.audit_read(server, "/papo/admin/audit-logs?order=desc&entity_type=user")
            self.settled(t, lambda: "role.create" not in self.screen(t))
            # Both buttons share one row, and each takes its own clicks.
            row = next(line for line in t.screen.display if "Aplicar filtros" in line)
            self.assertIn("Limpar filtros", row)
            self.click(t, "Limpar filtros")
            self.wait(t, "role.create")
            # Actions seen in the log can be chosen; ← from Todas wraps to the last.
            self.click(t, "Ação:")
            self.wait(t, "< user.ban >")
            # The author is found by name in the member directory.
            self.type_in(t, "Feito por", "ali")
            self.click(t, "Álice (@alice)")
            self.wait(t, "Qualquer pessoa")
            self.click(t, "Aplicar filtros")
            self.wait(t, "▾ Filtros (2 ativos)")
            self.audit_read(
                server, f"/papo/admin/audit-logs?order=desc&action=user.ban&actor_id={uuid(4)}"
            )
            self.settled(t, lambda: "josé" not in self.screen(t).split("Filtros")[-1])
            # An event narrows the filters to its action or its author.
            self.click(t, "Limpar filtros")
            self.wait(t, "role.create")
            self.click(t, "role.create")
            self.wait(t, "Só as ações de")
            self.click(t, "Só a ação role.create")
            self.wait(t, "▾ Filtros (1 ativo)")
            self.audit_read(server, "/papo/admin/audit-logs?order=desc&action=role.create")

    def test_audit_filters_by_date(self):
        with ServerAdminMock() as server:
            t = self.audit(server)
            self.type_in(t, "De", "31/02/2026")
            self.click(t, "Aplicar filtros")
            self.wait(t, "Data inválida")
            self.refused_field(t, "De")
            reads = len(self.audit_reads(server))
            self.type_in(t, "De", "12/10/2026")
            self.type_in(t, "Até", "11/10/2026")
            self.click(t, "Aplicar filtros")
            self.wait(t, "A data inicial é depois da final.")
            self.assertEqual(len(self.audit_reads(server)), reads)
            self.type_in(t, "De", "11/10/2026")
            self.click(t, "Aplicar filtros")
            self.wait(t, "▾ Filtros (2 ativos)")
            # "Até" goes to the server; "De" ends the pages at older events.
            self.audit_read(
                server, "/papo/admin/audit-logs?order=desc&until=2026-10-11T23%3A59%3A59Z"
            )
            t.send("\t")
            for _ in range(6):
                t.send("\x1b[6~")
                t.read(0.05)
            t.read(0.5)
            self.assertNotIn("Carregar mais…", self.screen(t))
            self.assertEqual(len(self.audit_reads(server)), reads + 1)
            # The form shows the dates in use after applying them.
            t.send("\x1b[5~" * 6)
            self.wait(t, "De:               11/10/2026")


if __name__ == "__main__":
    test_main(1)
