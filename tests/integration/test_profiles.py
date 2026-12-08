"""R3 persistence and discovery checks; all accounts and cookies are synthetic."""

from test_context import main as test_main

from test_context import argument

import json
import os
from pathlib import Path
import socket
import ssl
import subprocess
import tempfile
import unittest

from mock_server import MockServer

PROBE = argument(0)


def as_version(value, version, **changes):
    """value as a file of an earlier version: without what later versions added."""
    result = dict(value, version=version, **changes)
    if version < 16:
        result.pop("screen_share", None)
    if version < 17:
        result.pop("hardware_acceleration", None)
    if version < 18 and "screen_share" in result:
        result["screen_share"] = {k: v for k, v in result["screen_share"].items() if k != "audio"}
    return result


class ProfilesTests(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="papo-profiles-")
        self.addCleanup(self.temporary.cleanup)
        self.root = Path(self.temporary.name)
        self.path = self.root / "papo-tui" / "config.json"
        self.environment = dict(os.environ, XDG_CONFIG_HOME=str(self.root), NO_PROXY="*")
        for key in ("ALL_PROXY", "http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY"):
            self.environment.pop(key, None)

    def probe(self, *arguments, environment=None, timeout=25):
        result = subprocess.run(
            [PROBE, *arguments],
            env=environment or self.environment,
            capture_output=True,
            text=True,
            timeout=timeout,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        for secret in ("Synthetic!123", "user-fixture", "temporary-fixture"):
            self.assertNotIn(secret, result.stdout + result.stderr)
        return json.loads(result.stdout)

    def seed(self, value):
        self.path.parent.mkdir(mode=0o700, parents=True, exist_ok=True)
        self.path.write_text(json.dumps(value) if not isinstance(value, str) else value)
        self.path.chmod(0o600)

    @staticmethod
    def configuration(profiles=(), version=2, selected=None):
        result = {"version": version, "profiles": list(profiles), "selected_profile": selected}
        if version == 2:
            result.update(requests_per_second=10, request_burst=25)
        return result

    def add(self, name="Comunidade", url="https://example.com:8443/papo///", allow="deny"):
        result = self.probe("add", name, url, allow)
        self.assertTrue(result["ok"], result["message"])
        return result["id"]

    def test_app_modes_migrate_and_preserve_other_preferences(self):
        for version in (1, 2, 3, 4, 5):
            with self.subTest(version=version):
                value = self.configuration(version=1)
                value["version"] = version
                if version >= 2:
                    value.update(requests_per_second=3, request_burst=7)
                if version >= 3:
                    value.update(desktop_notifications=False, notification_preview=False)
                if version >= 4:
                    value["app_mode"] = "normal"
                if version >= 5:
                    value["members_by_status"] = True
                self.seed(value)
                self.assertEqual(self.probe("list")["app_mode"], "normal")
                self.assertTrue(self.probe("mode", "light")["ok"])
                saved = json.loads(self.path.read_text(encoding="utf-8"))
                self.assertEqual((saved["version"], saved["app_mode"]), (18, "light"))
                self.assertEqual(saved["request_burst"], 7 if version >= 2 else 25)
                self.assertEqual(saved["player_volume"], 50)
                self.assertEqual(self.probe("list")["app_mode"], "light")
                self.assertTrue(self.probe("mode", "ultralight")["ok"])
                previous = self.path.read_bytes()
                self.assertFalse(self.probe("mode", "unknown")["ok"])
                self.assertEqual(self.path.read_bytes(), previous)

    def test_player_volume_persists_migrates_and_rejects_invalid_levels(self):
        self.assertEqual(self.probe("list")["player_volume"], 50)
        self.assertTrue(self.probe("volume", "80")["ok"])
        self.assertEqual(self.probe("list")["player_volume"], 80)
        saved = json.loads(self.path.read_text())
        self.assertEqual((saved["version"], saved["player_volume"]), (18, 80))
        self.assertTrue(self.probe("volume", "0")["ok"])
        self.assertTrue(self.probe("volume", "100")["ok"])
        self.assertEqual(self.probe("list")["player_volume"], 100)
        before = self.path.read_bytes()
        for level in ("-1", "101", "abc", "", "12.5"):
            with self.subTest(level=level):
                self.assertFalse(self.probe("volume", level)["ok"])
                self.assertEqual(self.path.read_bytes(), before)
        self.assertEqual(self.probe("list")["player_volume"], 100)
        saved = json.loads(self.path.read_text())
        saved["player_volume"] = 900
        self.seed(saved)
        self.assertFalse(self.probe("list")["writable"])
        self.assertFalse(self.probe("volume", "70")["ok"])
        self.assertEqual(self.path.read_bytes(), json.dumps(saved).encode())

    def test_member_grouping_persists_and_preserves_other_preferences(self):
        self.add()
        self.assertFalse(self.probe("list")["members_by_status"])
        self.assertTrue(self.probe("member-grouping", "status")["ok"])
        self.assertTrue(self.probe("list")["members_by_status"])
        self.assertTrue(self.probe("mode", "light")["ok"])
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertTrue(saved["members_by_status"])
        self.assertEqual(saved["app_mode"], "light")
        saved["members_by_status"] = "invalid"
        self.seed(saved)
        previous = self.path.read_bytes()
        self.assertFalse(self.probe("list")["writable"])
        self.assertEqual(self.path.read_bytes(), previous)

    def test_unknown_persisted_mode_preserves_file_and_blocks_saving(self):
        self.add()
        value = json.loads(self.path.read_text(encoding="utf-8"))
        value["app_mode"] = "unknown"
        self.seed(value)
        previous = self.path.read_bytes()
        self.assertFalse(self.probe("list")["writable"])
        self.assertFalse(self.probe("mode", "light")["ok"])
        self.assertEqual(self.path.read_bytes(), previous)

    def test_crud_ids_restart_selection_and_no_credentials(self):
        first = self.add()
        second = self.add("Trabalho", "https://example.com:9443/papo")
        self.assertNotEqual(first, second)
        self.assertEqual(len(first), 32)
        result = self.probe(
            "edit", first, "Renomeado 界", "https://example.com:8443/new-prefix", "deny"
        )
        self.assertTrue(result["ok"])
        self.assertEqual(result["id"], first)
        self.assertTrue(self.probe("select", first, "deny")["ok"])
        restored = self.probe("list")
        self.assertEqual(restored["selected"], first)
        self.assertEqual(
            restored["profiles"][0],
            {"id": first, "name": "Renomeado 界", "url": "https://example.com:8443/new-prefix"},
        )
        self.assertEqual(self.path.stat().st_mode & 0o7777, 0o600)
        self.assertEqual(self.path.parent.stat().st_mode & 0o7777, 0o700)
        persisted = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual(
            set(persisted),
            {
                "version",
                "profiles",
                "selected_profile",
                "requests_per_second",
                "request_burst",
                "desktop_notifications",
                "notification_preview",
                "notification_sounds",
                "app_mode",
                "language",
                "update_check",
                "update_prereleases",
                "screen_share",
                "hardware_acceleration",
                "members_by_status",
                "player_volume",
                "audio",
                "shortcuts",
                "accessibility",
            },
        )
        self.assertTrue(all(set(item) == {"id", "name", "url"} for item in persisted["profiles"]))
        self.assertEqual(list(self.path.parent.glob("config.tmp.*")), [])
        self.assertTrue(self.probe("remove", first)["ok"])
        restored = self.probe("list")
        self.assertEqual(restored["selected"], "")
        self.assertEqual([item["id"] for item in restored["profiles"]], [second])

    def test_url_and_name_validation_leave_previous_file_unchanged(self):
        self.add()
        previous = self.path.read_bytes()
        urls = (
            "",
            "ftp://example.com",
            "http://example.com",
            "https://u:p@example.com",
            "https://@example.com",
            "https://example.com?",
            "https://example.com/#",
            "https://example.com?q=x",
            "https://example.com:65536",
            "https://example.com:wrong",
            "https://example.com:-1",
        )
        for url in urls:
            with self.subTest(url=url):
                self.assertFalse(self.probe("add", "Invalid", url, "allow")["ok"])
                self.assertEqual(self.path.read_bytes(), previous)
        for name in ("", "   ", "a\nname", "a\x1bname", "a\x7fname", "a\u0085name", "é" * 65):
            with self.subTest(name=repr(name)):
                self.assertFalse(self.probe("add", name, "https://example.com", "deny")["ok"])
                self.assertEqual(self.path.read_bytes(), previous)
        self.add("é" * 64, "https://example.com")

    def test_local_http_requires_explicit_policy_for_add_edit_and_select(self):
        url = "http://127.0.0.1:8080/prefix"
        self.assertFalse(self.probe("add", "Local", url, "deny")["ok"])
        first = self.add("Local", url, "allow")
        self.assertEqual(self.probe("list")["profiles"][0]["url"], url)
        self.assertFalse(self.probe("select", first, "deny")["ok"])
        self.assertTrue(self.probe("select", first, "allow")["ok"])
        self.assertFalse(self.probe("edit", first, "Local", url, "deny")["ok"])
        self.add("IPv6", "http://[::1]:8080/papo", "allow")

    def test_url_without_scheme_defaults_to_https(self):
        for typed, saved in (
            ("example.com", "https://example.com"),
            ("example.com:8443/papo/", "https://example.com:8443/papo"),
            ("localhost:8080", "https://localhost:8080"),
        ):
            with self.subTest(url=typed):
                profile = self.add("Sem esquema", typed, "deny")
                stored = {item["id"]: item["url"] for item in self.probe("list")["profiles"]}
                self.assertEqual(stored[profile], saved)
        for url in ("u:p@example.com", "example.com?q=x", "example.com:65536"):
            with self.subTest(url=url):
                self.assertFalse(self.probe("add", "Invalid", url, "deny")["ok"])

    def test_rate_preferences_validation_restart_and_v1_migration(self):
        first = self.add()
        legacy = self.configuration(
            json.loads(self.path.read_text(encoding="utf-8"))["profiles"], version=1, selected=first
        )
        self.seed(legacy)
        before = self.path.read_bytes()
        self.assertEqual(self.probe("list")["requests_per_second"], 10)
        self.assertEqual(self.path.read_bytes(), before)
        self.assertTrue(self.probe("rate", "2.5", "3")["ok"])
        self.assertEqual(json.loads(self.path.read_text(encoding="utf-8"))["version"], 18)
        restored = self.probe("list")
        self.assertEqual(
            (restored["requests_per_second"], restored["request_burst"], restored["selected"]),
            (2.5, 3, first),
        )
        before = self.path.read_bytes()
        for rate, burst in (
            ("0", "1"),
            ("-1", "1"),
            ("NaN", "1"),
            ("1e999", "1"),
            ("true", "1"),
            ("2", "0"),
            ("2", "-1"),
            ("2", "1.5"),
            ("2", "4294967296"),
            ("2", "true"),
        ):
            with self.subTest(rate=rate, burst=burst):
                self.assertFalse(self.probe("rate", rate, burst)["ok"])
                self.assertEqual(self.path.read_bytes(), before)
        self.assertTrue(self.probe("rate", "10", "25")["ok"])

    def test_notifications_defaults_v2_migration_restart_and_invalid_boolean(self):
        self.seed(self.configuration())
        before = self.path.read_bytes()
        defaults = self.probe("list")
        self.assertTrue(defaults["desktop_notifications"])
        self.assertTrue(defaults["notification_preview"])
        self.assertEqual(before, self.path.read_bytes())
        self.assertTrue(self.probe("notifications", "false", "false")["ok"])
        loaded = self.probe("list")
        self.assertFalse(loaded["desktop_notifications"])
        self.assertFalse(loaded["notification_preview"])
        valid = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual(valid["version"], 18)
        valid["notification_preview"] = "false"
        self.seed(valid)
        before = self.path.read_bytes()
        self.assertFalse(self.probe("list")["writable"])
        self.assertFalse(self.probe("notifications", "true", "true")["ok"])
        self.assertEqual(before, self.path.read_bytes())

    def test_device_sound_switch_defaults_on_migrates_and_rejects_invalid_values(self):
        # Version 7 files have no sound switch: sounds stay on until turned off.
        self.seed(self.configuration())
        self.assertTrue(self.probe("list")["notification_sounds"])
        self.assertTrue(self.probe("sounds", "false")["ok"])
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual((saved["version"], saved["notification_sounds"]), (18, False))
        self.assertFalse(self.probe("list")["notification_sounds"])
        legacy = as_version(saved, 7)
        for key in (
            "notification_sounds",
            "language",
            "shortcuts",
            "accessibility",
            "update_check",
            "update_prereleases",
        ):
            del legacy[key]
        self.seed(legacy)
        self.assertTrue(self.probe("list")["notification_sounds"])
        # Files from version 8 on must carry the switch, as a boolean.
        for broken in (
            {k: v for k, v in saved.items() if k != "notification_sounds"},
            dict(saved, notification_sounds="false"),
        ):
            with self.subTest(broken=broken.get("notification_sounds")):
                self.seed(broken)
                before = self.path.read_bytes()
                self.assertFalse(self.probe("list")["writable"])
                self.assertFalse(self.probe("sounds", "true")["ok"])
                self.assertEqual(before, self.path.read_bytes())

    def test_language_defaults_to_system_migrates_and_rejects_invalid_values(self):
        # Files before version 9 have no language: the system language applies.
        self.seed(self.configuration())
        self.assertEqual(self.probe("list")["language"], "system")
        self.assertTrue(self.probe("language", "en")["ok"])
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual((saved["version"], saved["language"]), (18, "en"))
        self.assertEqual(self.probe("list")["language"], "en")
        self.assertTrue(self.probe("language", "pt")["ok"])
        self.assertEqual(self.probe("list")["language"], "pt")
        before = self.path.read_bytes()
        self.assertFalse(self.probe("language", "fr")["ok"])
        self.assertEqual(self.path.read_bytes(), before)
        legacy = {
            k: v
            for k, v in saved.items()
            if k
            not in ("language", "shortcuts", "accessibility", "update_check", "update_prereleases")
        }
        self.seed(as_version(legacy, 8))
        self.assertEqual(self.probe("list")["language"], "system")
        missing = {k: v for k, v in saved.items() if k != "language"}
        for broken in (missing, dict(saved, language="EN"), dict(saved, language=1)):
            with self.subTest(broken=broken.get("language")):
                self.seed(broken)
                before = self.path.read_bytes()
                self.assertFalse(self.probe("list")["writable"])
                self.assertFalse(self.probe("language", "en")["ok"])
                self.assertEqual(before, self.path.read_bytes())

    def test_shortcuts_store_only_changes_migrate_and_reject_invalid_keys(self):
        # Files before version 10 have no shortcuts: every command keeps its default keys.
        self.seed(self.configuration())
        self.assertEqual(self.probe("list")["shortcuts"], {})
        changed = {
            "conversation.switcher": ["alt+k", "f3"],
            "selection.reply": [],
            "future.action": ["ctrl+alt+z"],
        }
        self.assertTrue(self.probe("shortcuts", json.dumps(changed))["ok"])
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual((saved["version"], saved["shortcuts"]), (18, changed))
        self.assertEqual(self.probe("list")["shortcuts"], changed)
        # Another setting keeps them, including the id this version does not know.
        self.assertTrue(self.probe("sounds", "false")["ok"])
        self.assertEqual(json.loads(self.path.read_text(encoding="utf-8"))["shortcuts"], changed)
        legacy = {
            k: v
            for k, v in saved.items()
            if k not in ("shortcuts", "accessibility", "update_check", "update_prereleases")
        }
        self.seed(as_version(legacy, 9))
        self.assertEqual(self.probe("list")["shortcuts"], {})
        for broken in (
            legacy,
            dict(saved, shortcuts=[]),
            dict(saved, shortcuts={"app.quit": []}),
            dict(saved, shortcuts={"conversation.switcher": ["k"]}),
            dict(saved, shortcuts={"conversation.switcher": ["ctrl+h"]}),
            dict(saved, shortcuts={"Bad Id": []}),
        ):
            with self.subTest(broken=broken.get("shortcuts")):
                self.seed(broken)
                before = self.path.read_bytes()
                self.assertFalse(self.probe("list")["writable"])
                self.assertFalse(self.probe("shortcuts", "{}")["ok"])
                self.assertEqual(before, self.path.read_bytes())

    def test_accessibility_defaults_migrate_and_reject_invalid_values(self):
        # Files before version 11 have no accessibility choices: the defaults apply.
        defaults = {
            "contrast": "default",
            "colorblind": False,
            "cues": False,
            "role_colors": "original",
            "screen_reader": False,
            "symbols": "icons",
            "message_emoji": "images",
            "borders": "lines",
            "visual_alert": "off",
            "notice_duration": "short",
            "mouse": True,
            "confirm_exit": False,
        }
        self.seed(self.configuration())
        self.assertEqual(self.probe("list")["accessibility"], defaults)
        chosen = {
            "contrast": "high",
            "colorblind": True,
            "cues": True,
            "role_colors": "adjusted",
            "screen_reader": True,
            "symbols": "text",
            "message_emoji": "names",
            "borders": "ascii",
            "visual_alert": "flash",
            "notice_duration": "keypress",
            "mouse": False,
            "confirm_exit": True,
        }
        self.assertTrue(self.probe("accessibility", json.dumps(chosen))["ok"])
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual((saved["version"], saved["accessibility"]), (18, chosen))
        self.assertEqual(self.probe("list")["accessibility"], chosen)
        # Files before version 14 have no update switches either.
        older = {k: v for k, v in saved.items() if k not in ("update_check", "update_prereleases")}
        legacy = {k: v for k, v in older.items() if k != "accessibility"}
        self.seed(as_version(legacy, 10))
        self.assertEqual(self.probe("list")["accessibility"], defaults)
        # Version 11 files carry the first four choices only.
        first = {k: chosen[k] for k in ("contrast", "colorblind", "cues", "role_colors")}
        self.seed(as_version(older, 11, accessibility=first))
        self.assertEqual(self.probe("list")["accessibility"], {**defaults, **first})
        # Version 12 files carry the first eight.
        eight = {k: chosen[k] for k in list(chosen)[:8]}
        self.seed(as_version(older, 12, accessibility=eight))
        self.assertEqual(self.probe("list")["accessibility"], {**defaults, **eight})
        # Version 13 files carry all twelve.
        self.seed(as_version(older, 13))
        self.assertEqual(self.probe("list")["accessibility"], chosen)
        for broken in (
            legacy,
            dict(saved, accessibility=dict(chosen, contrast="max")),
            dict(saved, accessibility=dict(chosen, cues="yes")),
            dict(saved, accessibility={k: v for k, v in chosen.items() if k != "cues"}),
            dict(saved, accessibility=dict(chosen, extra=True)),
            dict(saved, accessibility=dict(chosen, borders="double")),
            dict(saved, accessibility=dict(chosen, screen_reader="on")),
            as_version(older, 11),
            as_version(older, 12),
            dict(saved, accessibility=dict(chosen, visual_alert="loud")),
            dict(saved, accessibility=dict(chosen, mouse="off")),
        ):
            with self.subTest(broken=broken.get("accessibility")):
                self.seed(broken)
                before = self.path.read_bytes()
                self.assertFalse(self.probe("list")["writable"])
                self.assertFalse(self.probe("accessibility", json.dumps(defaults))["ok"])
                self.assertEqual(before, self.path.read_bytes())

    def test_update_check_defaults_on_migrates_and_rejects_invalid_values(self):
        # Files before version 14 have no switch: the daily check stays on.
        self.seed(self.configuration())
        self.assertTrue(self.probe("list")["update_check"])
        self.assertTrue(self.probe("update-check", "false")["ok"])
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual((saved["version"], saved["update_check"]), (18, False))
        self.assertFalse(self.probe("list")["update_check"])
        legacy = {k: v for k, v in saved.items() if k not in ("update_check", "update_prereleases")}
        self.seed(as_version(legacy, 13))
        self.assertTrue(self.probe("list")["update_check"])
        self.assertTrue(self.probe("update-check", "true")["ok"])
        self.assertTrue(json.loads(self.path.read_text(encoding="utf-8"))["update_check"])
        legacy = {k: v for k, v in saved.items() if k != "update_check"}
        # Files from version 14 on must carry the switch, as a boolean.
        for broken in (legacy, dict(saved, update_check="false"), dict(saved, update_check=1)):
            with self.subTest(broken=broken.get("update_check")):
                self.seed(broken)
                before = self.path.read_bytes()
                self.assertFalse(self.probe("list")["writable"])
                self.assertFalse(self.probe("update-check", "true")["ok"])
                self.assertEqual(before, self.path.read_bytes())

    def test_hardware_acceleration_defaults_on_migrates_and_rejects_invalid_values(self):
        # Files before version 17 have no switch: the graphics card may decode.
        on = dict(saved=True, applied=True)
        self.seed(self.configuration())
        self.assertEqual(self.probe("list")["hardware_acceleration"], on)
        # Saving it tells the rest of the program at once, and again on each load.
        off = dict(saved=False, applied=False)
        changed = self.probe("hardware", "false")
        self.assertTrue(changed["ok"])
        self.assertEqual(changed["hardware_acceleration"], off)
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual((saved["version"], saved["hardware_acceleration"]), (18, False))
        self.assertEqual(self.probe("list")["hardware_acceleration"], off)
        # Another preference keeps it, and a version 16 file gains the default.
        self.assertTrue(self.probe("update-check", "false")["ok"])
        self.assertEqual(self.probe("list")["hardware_acceleration"], off)
        self.seed(as_version(saved, 16))
        listed = self.probe("list")
        self.assertTrue(listed["writable"])
        self.assertEqual(listed["hardware_acceleration"], on)
        # Files from version 17 on must carry the switch, as a boolean.
        legacy = {k: v for k, v in saved.items() if k != "hardware_acceleration"}
        for broken in (
            legacy,
            dict(saved, hardware_acceleration="false"),
            dict(saved, hardware_acceleration=0),
        ):
            with self.subTest(broken=broken.get("hardware_acceleration")):
                self.seed(broken)
                before = self.path.read_bytes()
                listed = self.probe("list")
                self.assertFalse(listed["writable"])
                # A file that is not read leaves the card allowed, as without one.
                self.assertEqual(listed["hardware_acceleration"], on)
                self.assertFalse(self.probe("hardware", "true")["ok"])
                self.assertEqual(before, self.path.read_bytes())

    def test_screen_share_choices_default_migrate_and_reject_invalid_values(self):
        # Files before version 16 have no choices: 1080p, 15 a second, pointer and sound sent.
        defaults = dict(height=1080, framerate=15, cursor=True, audio=True)
        self.seed(self.configuration())
        self.assertEqual(self.probe("list")["screen_share"], defaults)
        self.assertTrue(self.probe("screen-share", "720", "30", "false", "false")["ok"])
        chosen = dict(height=720, framerate=30, cursor=False, audio=False)
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual((saved["version"], saved["screen_share"]), (18, chosen))
        self.assertEqual(self.probe("list")["screen_share"], chosen)
        # Another preference keeps them, and a version 15 file gains the defaults.
        self.assertTrue(self.probe("update-check", "false")["ok"])
        self.assertEqual(self.probe("list")["screen_share"], chosen)
        self.seed(as_version(saved, 15))
        listed = self.probe("list")
        self.assertTrue(listed["writable"])
        self.assertEqual(listed["screen_share"], defaults)
        # Files of versions 16 and 17 have the three choices and send the sound, as by default.
        for version in (16, 17):
            self.seed(as_version(saved, version))
            listed = self.probe("list")
            self.assertTrue(listed["writable"])
            self.assertEqual(listed["screen_share"], dict(chosen, audio=True))
        self.assertTrue(self.probe("screen-share", "720", "30", "false", "true")["ok"])
        self.assertEqual(self.probe("list")["screen_share"], dict(chosen, audio=True))
        # Values the dialog does not offer are refused and nothing is written.
        before = self.path.read_bytes()
        for height, framerate in (("480", "15"), ("1080", "60"), ("0", "0"), ("2160", "30")):
            self.assertFalse(self.probe("screen-share", height, framerate, "true", "true")["ok"])
        self.assertEqual(before, self.path.read_bytes())
        # Files from version 18 on must carry all four, of the right types.
        for broken in (
            {k: v for k, v in saved.items() if k != "screen_share"},
            dict(saved, screen_share=dict(chosen, height=1440)),
            dict(saved, screen_share=dict(chosen, framerate=24)),
            dict(saved, screen_share=dict(chosen, cursor="yes")),
            dict(saved, screen_share=dict(chosen, audio="yes")),
            dict(saved, screen_share=dict(chosen, height="720")),
            dict(saved, screen_share={k: v for k, v in chosen.items() if k != "cursor"}),
            dict(saved, screen_share={k: v for k, v in chosen.items() if k != "audio"}),
            dict(saved, screen_share=dict(chosen, microphone=True)),
            dict(saved, screen_share=[720, 30, False, False]),
        ):
            with self.subTest(broken=broken.get("screen_share")):
                self.seed(broken)
                before = self.path.read_bytes()
                self.assertFalse(self.probe("list")["writable"])
                self.assertFalse(self.probe("screen-share", "1080", "15", "true", "true")["ok"])
                self.assertEqual(before, self.path.read_bytes())
        # The older formats keep their three: a file of version 17 with the sound is damaged.
        self.seed(dict(as_version(saved, 17), screen_share=chosen))
        self.assertFalse(self.probe("list")["writable"])

    def test_prereleases_default_off_migrate_and_reject_invalid_values(self):
        # Files before version 15 have no switch: only final versions are offered.
        self.seed(self.configuration())
        self.assertFalse(self.probe("list")["update_prereleases"])
        self.assertTrue(self.probe("update-prereleases", "true")["ok"])
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual((saved["version"], saved["update_prereleases"]), (18, True))
        self.assertTrue(self.probe("list")["update_prereleases"])
        # Another preference keeps it, and a version 14 file gains it turned off.
        self.assertTrue(self.probe("update-check", "false")["ok"])
        self.assertTrue(self.probe("list")["update_prereleases"])
        legacy = {k: v for k, v in saved.items() if k != "update_prereleases"}
        self.seed(as_version(legacy, 14))
        listed = self.probe("list")
        self.assertTrue(listed["writable"])
        self.assertFalse(listed["update_prereleases"])
        self.assertTrue(self.probe("update-prereleases", "false")["ok"])
        upgraded = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual((upgraded["version"], upgraded["update_prereleases"]), (18, False))
        # Files from version 15 on must carry the switch, as a boolean.
        for broken in (
            legacy,
            dict(saved, update_prereleases="true"),
            dict(saved, update_prereleases=1),
        ):
            with self.subTest(broken=broken.get("update_prereleases")):
                self.seed(broken)
                before = self.path.read_bytes()
                self.assertFalse(self.probe("list")["writable"])
                self.assertFalse(self.probe("update-prereleases", "true")["ok"])
                self.assertEqual(before, self.path.read_bytes())

    def test_invalid_configuration_is_preserved_and_partial_data_discarded(self):
        bad_profile = {"id": "0" * 32, "name": "Valid", "url": "https://example.com"}
        malformed = self.configuration([bad_profile, {"id": "wrong"}])
        malformed.update(requests_per_second=3.5, request_burst=2)
        cases = (
            "{broken",
            {"version": 999},
            malformed,
            self.configuration([bad_profile, bad_profile]),
            {**self.configuration(), "requests_per_second": 0},
            {**self.configuration(), "request_burst": 1.5},
            {**self.configuration(), "password": "forbidden-fixture"},
        )
        for value in cases:
            with self.subTest(value=value):
                self.seed(value)
                before = self.path.read_bytes()
                loaded = self.probe("list")
                self.assertFalse(loaded["writable"])
                self.assertEqual(loaded["profiles"], [])
                self.assertEqual((loaded["requests_per_second"], loaded["request_burst"]), (10, 25))
                self.assertFalse(self.probe("add", "New", "https://example.com", "deny")["ok"])
                self.assertEqual(self.path.read_bytes(), before)
        self.seed(self.configuration())
        self.assertTrue(self.probe("list")["writable"])

    def test_a_newer_format_is_told_apart_from_a_damaged_file(self):
        fresh = self.probe("list")
        self.assertEqual((fresh["file_state"], fresh["file_version"]), ("ready", 0))
        self.assertEqual(fresh["path"], str(self.path))
        self.add()
        saved = json.loads(self.path.read_text(encoding="utf-8"))
        self.assertEqual(self.probe("list")["file_state"], "ready")
        # The next format: sound JSON that this build does not know.
        following = saved["version"] + 1
        newer = dict(saved, version=following, extra={})
        self.seed(newer)
        before = self.path.read_bytes()
        loaded = self.probe("list")
        self.assertEqual((loaded["file_state"], loaded["file_version"]), ("newer", following))
        self.assertFalse(loaded["writable"])
        self.assertEqual(loaded["profiles"], [])
        self.assertIn("mais nova", loaded["message"])
        self.assertIn(f"formato {following}; esta lê até o {following - 1}", loaded["message"])
        refused = self.probe("language", "en")
        self.assertFalse(refused["ok"])
        self.assertIn("mais nova", refused["message"])
        self.assertEqual(self.path.read_bytes(), before)
        # Damage, and a known format with the wrong content, are not a newer version.
        for value in (
            "{broken",
            dict(saved, version=str(following)),
            dict(saved, app_mode="unknown"),
        ):
            with self.subTest(value=value):
                self.seed(value)
                before = self.path.read_bytes()
                loaded = self.probe("list")
                self.assertEqual((loaded["file_state"], loaded["file_version"]), ("invalid", 0))
                self.assertIn("inválida", loaded["message"])
                refused = self.probe("language", "en")
                self.assertFalse(refused["ok"])
                self.assertNotIn("mais nova", refused["message"])
                self.assertIn("corrija o arquivo", refused["message"])
                self.assertEqual(self.path.read_bytes(), before)
        # A file that is not a private regular file is neither.
        self.path.unlink()
        self.path.mkdir()
        self.assertEqual(self.probe("list")["file_state"], "unreadable")
        self.path.rmdir()
        self.seed(saved)
        self.assertEqual(self.probe("list")["file_state"], "ready")

    def test_links_fifo_and_oversized_configuration_are_rejected(self):
        self.path.parent.mkdir(mode=0o700)
        outside = self.root / "outside.json"
        outside.write_text(json.dumps(self.configuration()))
        original = outside.read_bytes()
        self.path.symlink_to(outside)
        self.assertFalse(self.probe("list")["writable"])
        self.path.unlink()
        os.link(outside, self.path)
        self.assertFalse(self.probe("list")["writable"])
        self.path.unlink()
        os.mkfifo(self.path)
        self.assertFalse(self.probe("list", timeout=3)["writable"])
        self.path.unlink()
        self.seed(" " * (256 * 1024 + 1))
        self.assertFalse(self.probe("list")["writable"])
        self.assertEqual(outside.read_bytes(), original)
        self.path.unlink()
        self.path.parent.rmdir()
        self.path.parent.symlink_to(self.root)
        self.assertFalse(self.probe("list")["writable"])

    def test_concurrent_writers_lock_and_profile_limit(self):
        result = self.probe("stale")
        self.assertFalse(result["ok"])
        self.assertIn("outro processo", result["message"])
        self.assertEqual([p["name"] for p in self.probe("list")["profiles"]], ["Other writer"])
        before = self.path.read_bytes()
        self.assertFalse(self.probe("locked")["ok"])
        self.assertEqual(self.path.read_bytes(), before)
        items = [
            {"id": f"{i:032x}", "name": f"Perfil {i}", "url": "https://example.com"}
            for i in range(64)
        ]
        self.seed(self.configuration(items))
        before = self.path.read_bytes()
        self.assertFalse(self.probe("add", "Overflow", "https://example.com", "deny")["ok"])
        self.assertEqual(self.path.read_bytes(), before)

    def test_home_fallback_is_isolated_and_permissions_are_repaired(self):
        environment = dict(self.environment, HOME=str(self.root), XDG_CONFIG_HOME="relative")
        result = self.probe(
            "add", "Fallback", "https://example.com", "deny", environment=environment
        )
        self.assertTrue(result["ok"])
        path = self.root / ".config" / "papo-tui" / "config.json"
        self.assertTrue(path.is_file())
        path.chmod(0o644)
        path.parent.chmod(0o755)
        self.assertTrue(self.probe("list", environment=environment)["writable"])
        self.assertEqual(path.stat().st_mode & 0o7777, 0o600)
        self.assertEqual(path.parent.stat().st_mode & 0o7777, 0o700)

    def test_public_private_discovery_prefix_and_no_login(self):
        for scenario, public in (("public", True), ("private", False)):
            with self.subTest(scenario=scenario), MockServer(scenario) as server:
                result = self.probe("discover", server.url + "///", "allow")
                self.assertTrue(result["identified"], result["message"])
                self.assertEqual(result["name"], "Comunidade")
                self.assertEqual(result["public"], public)
                self.assertEqual([r[1] for r in server.requests], ["/papo/health", "/papo/server"])
                self.assertTrue(all(r[0] == "GET" and r[2] is None for r in server.requests))

    def test_discovery_errors_and_explicit_http_policy(self):
        for scenario, message in (
            ("no-health", "/health"),
            ("unavailable", "indisponível"),
            ("uninitialized", "não inicializada"),
            ("invalid", "incompatível"),
            ("missing-public", "incompatível"),
            ("oversized", "grande demais"),
            ("health-limited", "Limite de requisições"),
        ):
            with self.subTest(scenario=scenario), MockServer(scenario) as server:
                result = self.probe("discover", server.url, "allow")
                self.assertFalse(result["identified"])
                self.assertIn(message, result["message"])
                self.assertLessEqual(len(server.requests), 2)
        with MockServer() as server:
            self.assertIn("--allow-local-http", self.probe("discover", server.url)["message"])
            self.assertEqual(server.requests, [])
        result = self.probe("discover", "https://papo-r3-does-not-exist.invalid")
        self.assertIn("DNS", result["message"])
        with socket.socket() as unused:
            unused.bind(("127.0.0.1", 0))
            port = unused.getsockname()[1]
        self.assertIn(
            "recusada", self.probe("discover", f"http://127.0.0.1:{port}", "allow")["message"]
        )
        with MockServer("timeout") as server:
            self.assertIn("demorou", self.probe("discover", server.url, "allow")["message"])

    def test_redirect_does_not_contact_another_origin(self):
        with MockServer("redirect") as source, MockServer() as target:
            source.redirect_url = target.url
            self.assertIn("redirecionou", self.probe("discover", source.url, "allow")["message"])
            self.assertEqual(target.requests, [])

    def test_old_cookie_store_socket_and_delayed_responses_are_discarded(self):
        with MockServer() as source, MockServer() as target:
            target.name = "Outra instância"
            result = self.probe("switch", source.url, target.url)
            self.assertTrue(result["old_ready"])
            self.assertTrue(result["old_ws_open"])
            self.assertTrue(result["identified"])
            self.assertEqual(result["name"], target.name)
            self.assertTrue(all(r[2] is None for r in target.requests))
            self.assertTrue(any(r[1].endswith("/ws") for r in source.requests))
            self.assertFalse(source.ws_connected.is_set())
        with MockServer("slow-health") as source, MockServer() as target:
            source.name, target.name = "Resposta antiga", "Resposta atual"
            result = self.probe("pending", source.url, target.url)
            self.assertTrue(result["identified"])
            self.assertEqual(result["name"], "Resposta atual")
            self.assertEqual([r[1] for r in source.requests], ["/papo/health"])

    def test_global_rate_and_queued_cancellation_survive_client_recreation(self):
        with MockServer() as server:
            result = self.probe("queued-cancel", server.url)
            self.assertTrue(result["cancelled"])
            self.assertEqual(server.requests, [])
        with MockServer() as server:
            result = self.probe("rate-discovery", server.url)
            self.assertTrue(result["identified"])
            self.assertEqual(len(server.requests), 6)
            gaps = [b - a for a, b in zip(server.request_times, server.request_times[1:])]
            self.assertTrue(all(gap >= 0.45 for gap in gaps), gaps)

    def test_discovery_tls_ca_and_hostname_are_verified(self):
        cert, key = self.root / "cert.pem", self.root / "key.pem"
        subprocess.run(
            [
                "openssl",
                "req",
                "-x509",
                "-newkey",
                "rsa:2048",
                "-nodes",
                "-days",
                "1",
                "-keyout",
                str(key),
                "-out",
                str(cert),
                "-subj",
                "/CN=127.0.0.1",
                "-addext",
                "subjectAltName=IP:127.0.0.1",
            ],
            check=True,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
        )
        context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        context.load_cert_chain(cert, key)
        trusted = dict(self.environment, CURL_CA_BUNDLE=str(cert))
        untrusted = dict(self.environment)
        untrusted.pop("CURL_CA_BUNDLE", None)
        with MockServer(tls_context=context) as server:
            self.assertTrue(self.probe("discover", server.url, environment=trusted)["identified"])
            self.assertIn(
                "segura", self.probe("discover", server.url, environment=untrusted)["message"]
            )
            self.assertIn(
                "segura",
                self.probe(
                    "discover", server.url.replace("127.0.0.1", "localhost"), environment=trusted
                )["message"],
            )


if __name__ == "__main__":
    test_main(
        1,
    )
