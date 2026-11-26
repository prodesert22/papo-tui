"""Sharing the screen through the desktop's chooser, on a private D-Bus.

A fake xdg-desktop-portal plays the desktop and prints what it is asked;
PAPO_VOICE_FAKE_MEDIA connects the call without WebRTC, so the PipeWire stream
it grants is never opened. PTY evidence, not a real desktop.
"""

from test_context import main as test_main

from test_context import argument

import json
import os
import subprocess
import tempfile
import threading
import time
import unittest

FAKE = argument(1)
from history_mock import VOICE, uuid  # noqa: E402 - path and test arguments are prepared above
from realtime_mock import RealtimeMock  # noqa: E402 - shared fixture
from terminal_support import Terminal  # noqa: E402 - shared fixture

SELF = uuid(1)
OTHER = uuid(21)


class CallPortal(unittest.TestCase):
    def portal(self, mode):
        """Starts the fake desktop; returns the list its calls are appended to."""
        daemon = subprocess.Popen(
            [FAKE], stdout=subprocess.PIPE, text=True, env=dict(os.environ, PAPO_PORTAL_TEST=mode)
        )
        calls = []

        def stop():
            daemon.terminate()
            daemon.wait(timeout=5)
            daemon.stdout.close()

        self.addCleanup(stop)
        self.assertEqual(json.loads(daemon.stdout.readline())["call"], "ready")

        def read():
            for line in daemon.stdout:
                calls.append(json.loads(line))

        threading.Thread(target=read, daemon=True).start()
        return calls

    def screen(self, t):
        return "\n".join(t.screen.display)

    def settled(self, t, predicate, seconds=8):
        deadline = time.monotonic() + seconds
        while not predicate() and time.monotonic() < deadline:
            t.read(0.03)
        self.assertTrue(predicate(), self.screen(t))

    def wait(self, t, text, seconds=8):
        self.settled(t, lambda: text in self.screen(t), seconds)

    def shares(self, server):
        return [
            e["type"] for e in server.ws_messages if e.get("type", "").startswith("screen_share")
        ]

    def named(self, calls):
        return [c["call"] for c in calls]

    def join(self, server):
        """In the call's view, in a Wayland session, on the test's own bus."""
        # Alert sounds go to the null output, recorded in this log.
        sounds = tempfile.TemporaryDirectory(prefix="papo-test-sounds-")
        self.addCleanup(sounds.cleanup)
        t = Terminal(
            environment={
                "DBUS_SESSION_BUS_ADDRESS": os.environ["DBUS_SESSION_BUS_ADDRESS"],
                "PAPO_SOUND_LOG": os.path.join(sounds.name, "sounds.log"),
                "PAPO_VOICE_FAKE_MEDIA": "1",
                "WAYLAND_DISPLAY": "wayland-test",
            }
        )
        self.addCleanup(lambda: t.close() if t.process.poll() is None else None)
        t.send(server.url + "\tjosé\tSynthetic!123\n")
        self.wait(t, "Tempo real conectado")
        t.resize(30, 110)
        self.settled(t, lambda: any("♪ voz" in line[:25] for line in t.screen.display))
        server.emit(
            dict(
                type="presence_sync",
                members=[
                    dict(user_id=OTHER, status="online", status_message="", user_voice=[VOICE])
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
                active_speakers=[],
                members=[
                    dict(user_id=m, muted=m == SELF, camera_on=False, screen_sharing=False)
                    for m in (SELF, OTHER)
                ],
            )
        )
        self.wait(t, "[Sair da chamada]")
        t.click(row, 5)
        self.wait(t, "♪ voz · Chamada")
        return t

    def sharing(self, server, on):
        server.emit(
            dict(
                type="voice_state_update",
                channel_id=VOICE,
                user_id=SELF,
                muted=True,
                camera_on=False,
                screen_sharing=on,
            )
        )

    def test_the_desktop_is_asked_and_its_capture_ends_with_the_share(self):
        calls = self.portal("grant")
        with RealtimeMock() as server:
            t = self.join(server)
            t.send("s")
            # No list here: the desktop shows its own after [Compartilhar].
            self.wait(t, "O sistema pergunta qual tela ou janela")
            self.assertNotIn("O que compartilhar:\n", self.screen(t) + "\n")
            self.assertEqual(calls, [])
            # ↑ has nowhere to go; Tab twice reaches the pointer, Space hides it.
            t.send("\x1b[A\x1b[D\t\t ")
            self.wait(t, "[720p]")
            self.wait(t, "[ ] Mostrar o cursor")
            t.send("\r")
            self.settled(t, lambda: "OpenPipeWireRemote" in self.named(calls))
            self.assertEqual(
                self.named(calls), ["CreateSession", "SelectSources", "Start", "OpenPipeWireRemote"]
            )
            # A monitor or a window, one, asked for every time, pointer hidden.
            self.assertEqual(
                calls[1],
                dict(call="SelectSources", types=3, multiple=False, cursor_mode=1, persist_mode=0),
            )
            # The share starts only with the desktop's answer.
            self.settled(t, lambda: self.shares(server) == ["screen_share_start"])
            self.sharing(server, True)
            self.wait(t, "[▣ Parar]")
            self.assertNotIn("session-close", self.named(calls))
            # Stopping the share ends the desktop's capture too.
            t.send("s")
            self.settled(
                t, lambda: self.shares(server) == ["screen_share_start", "screen_share_stop"]
            )
            self.settled(t, lambda: "session-close" in self.named(calls))
            self.sharing(server, False)
            self.wait(t, "[▣ Compartilhar]")
            # The pointer is drawn when asked for.
            t.send("s")
            self.wait(t, "[ ] Mostrar o cursor")
            t.send("\t\t \r")
            self.settled(t, lambda: self.named(calls).count("SelectSources") == 2)
            self.assertEqual(
                [c for c in calls if c["call"] == "SelectSources"][1]["cursor_mode"], 2
            )
            self.settled(t, lambda: self.shares(server).count("screen_share_start") == 2)
            # Leaving the call ends the capture as well.
            closes = self.named(calls).count("session-close")
            t.send("x")
            self.settled(t, lambda: self.named(calls).count("session-close") == closes + 1)
            self.assertTrue(t.close())

    def test_the_capture_goes_on_while_another_server_is_shown(self):
        calls = self.portal("grant")
        with RealtimeMock() as server, RealtimeMock() as other:
            other.name = "Trabalho"
            t = self.join(server)
            t.send("s")
            self.wait(t, "O sistema pergunta qual tela ou janela")
            t.send("\r")
            self.settled(t, lambda: self.shares(server) == ["screen_share_start"])
            self.sharing(server, True)
            self.wait(t, "[▣ Parar]")
            # Another server's tab: the call and its share go on, and so does
            # the desktop's capture.
            row = next(y for y, line in enumerate(t.screen.display) if "+ Adicionar" in line)
            t.click(row, t.screen.display[row].index("+ Adicionar") + 2)
            self.wait(t, "URL do servidor")
            t.send(other.url + "\tjosé\tSynthetic!123\n")
            self.wait(t, "Trabalho")
            self.settled(t, lambda: "♪ voz · Chamada" not in self.screen(t))
            t.read(1.5)  # Negative temporal assertion: nothing ends the capture.
            self.assertNotIn("session-close", self.named(calls))
            self.assertEqual(self.shares(server), ["screen_share_start"])
            self.assertIn("Compartilhando a tela", self.screen(t))
            # Back in the call's server, stopping ends both.
            row = next(y for y, line in enumerate(t.screen.display) if "Comunidade" in line)
            t.click(row, t.screen.display[row].index("Comunidade") + 2)
            self.settled(t, lambda: any("♪ voz" in line[:25] for line in t.screen.display))
            row = next(y for y, line in enumerate(t.screen.display) if "♪ voz" in line[:25])
            t.click(row, 5)
            self.wait(t, "[▣ Parar]")
            t.send("s")
            self.settled(
                t, lambda: self.shares(server) == ["screen_share_start", "screen_share_stop"]
            )
            self.settled(t, lambda: "session-close" in self.named(calls))
            self.assertTrue(t.close())

    def refused(self, mode, notice):
        calls = self.portal(mode)
        with RealtimeMock() as server:
            t = self.join(server)
            t.send("s")
            self.wait(t, "O sistema pergunta qual tela ou janela")
            t.send("\r")
            # The footer may cut the notice short beside the others.
            self.wait(t, notice)
            self.wait(t, "[▣ Compartilhar]")
            # The session the desktop opened is closed again.
            self.settled(t, lambda: "session-close" in self.named(calls))
            self.assertNotIn("OpenPipeWireRemote", self.named(calls))
            self.assertEqual(self.shares(server), [])
            self.assertFalse(any(e.get("type") == "voice_leave" for e in server.ws_messages))
            self.assertTrue(t.close())

    def test_a_question_closed_in_the_desktop_shares_nothing(self):
        self.refused("decline", "Compartilhamento de tela can")

    def test_sources_the_desktop_refuses_share_nothing(self):
        self.refused("fail", "O sistema não ofereceu")

    def test_a_question_still_open_is_cancelled_with_s(self):
        calls = self.portal("wait")
        with RealtimeMock() as server:
            t = self.join(server)
            t.send("s")
            self.wait(t, "O sistema pergunta qual tela ou janela")
            t.send("\r")
            self.wait(t, "Escolha a tela ou janela")
            self.wait(t, "[▣ Aguardando…]")
            self.settled(t, lambda: "Start" in self.named(calls))
            t.send("s")
            self.wait(t, "Compartilhamento de tela can")
            self.wait(t, "[▣ Compartilhar]")
            # The desktop's question and its session are both closed.
            self.settled(t, lambda: "request-close" in self.named(calls))
            self.settled(t, lambda: "session-close" in self.named(calls))
            self.assertEqual(self.shares(server), [])
            self.assertTrue(t.close())

    def test_a_desktop_without_the_chooser_says_so(self):
        with RealtimeMock() as server:
            t = self.join(server)
            t.send("s")
            self.wait(t, "O sistema pergunta qual tela ou janela")
            t.send("\r")
            self.wait(t, "O sistema não ofereceu")
            self.wait(t, "[▣ Compartilhar]")
            self.assertEqual(self.shares(server), [])
            self.assertTrue(t.close())


if __name__ == "__main__":
    test_main(2)
