"""R4 integration with explicitly synthetic accounts and opaque cookies."""

from test_context import main as test_main

from test_context import argument

import json
import os
import subprocess
import unittest
from mock_server import MockServer

BINARY = argument(0)


class Sessions(unittest.TestCase):
    def probe(self, server, mode, **settings):
        environment = dict(os.environ, LC_ALL="C.UTF-8", **settings)
        result = subprocess.run(
            [BINARY, server.url, mode],
            env=environment,
            capture_output=True,
            text=True,
            encoding="utf-8",
            timeout=25,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertNotIn("Synthetic!123", result.stdout + result.stderr)
        self.assertNotIn("user-fixture", result.stdout + result.stderr)
        return json.loads(result.stdout)

    def count(self, server, path):
        return sum(r[1].endswith(path) for r in server.requests)

    def test_registration_requires_explicit_login_and_clears_cookie(self):
        with MockServer() as server:
            result = self.probe(server, "register")
            self.assertTrue(result["registered"])
            self.assertFalse(result["session"])
            self.assertEqual(self.count(server, "/auth/login"), 0)
            self.assertEqual(self.count(server, "/auth/whoami"), 0)
        with MockServer() as server:
            result = self.probe(server, "register-login")
            self.assertTrue(result["registered"] and result["session"])
            login = next(r for r in server.requests if r[1].endswith("/auth/login"))
            self.assertIsNone(login[2])

    def test_local_policy_before_http(self):
        for settings, field in (
            ({"PAPO_PROBE_USERNAME": "ab"}, 2),
            ({"PAPO_PROBE_PASSWORD": "A!1"}, 3),
            ({"PAPO_PROBE_PASSWORD": "synthetic!123"}, 3),
            ({"PAPO_PROBE_PASSWORD": "Synthetic123"}, 3),
        ):
            with self.subTest(settings=settings), MockServer() as server:
                result = self.probe(server, "register", **settings)
                self.assertEqual(result["input_error"], field)
                self.assertEqual(server.requests, [])

    def test_remote_policy_conflict_and_rate_limit_not_replayed(self):
        for scenario, field in (
            ("register-conflict", 2),
            ("register-policy", 0),
            ("register-limited", 0),
        ):
            with self.subTest(scenario=scenario), MockServer(scenario) as server:
                result = self.probe(server, "register")
                self.assertFalse(result["registered"])
                self.assertEqual(result["input_error"], field)
                self.assertEqual(self.count(server, "/auth/register"), 1)

    def test_private_registration_and_temporary_auth_expiration(self):
        for scenario, expected in (("private", True), ("private-expired", False)):
            with self.subTest(scenario=scenario), MockServer(scenario) as server:
                result = self.probe(server, "register", PAPO_PROBE_SERVER_PASSWORD="Server!123")
                self.assertEqual(result["registered"], expected)
                self.assertEqual(self.count(server, "/auth/login_server"), 1)
                request = next(r for r in server.requests if r[1].endswith("/auth/register"))
                self.assertEqual(request[2], "Auth=temporary-fixture")
                if not expected:
                    self.assertEqual(result["input_error"], 4)
        with MockServer("private-expired") as server:
            result = self.probe(server, "login", PAPO_PROBE_SERVER_PASSWORD="Server!123")
            self.assertEqual(result["input_error"], 4)
            self.assertEqual(self.count(server, "/auth/login"), 1)

    def test_refresh_serialized_and_new_cookie_confirmed(self):
        with MockServer() as server:
            result = self.probe(server, "refresh")
            self.assertTrue(
                result["initial"] and result["session"] and result["concurrent_blocked"]
            )
            self.assertEqual(server.refresh_count, 1)
            self.assertEqual(result["generation"], result["final_generation"])
            whoami = [r for r in server.requests if r[1].endswith("/auth/whoami")]
            self.assertEqual(whoami[-1][2], "Auth=rotated-fixture-1")

    def test_a_requested_refresh_waits_for_the_read_in_progress_and_runs_once(self):
        with MockServer() as server:
            result = self.probe(server, "refresh-after-read")
            self.assertTrue(result["requested"] and result["session"])
            self.assertEqual(result["status"], 200)
            self.assertEqual((server.api_count, server.refresh_count), (1, 1))
            paths = [request[1] for request in server.requests]
            read = next(n for n, path in enumerate(paths) if path.endswith("/fixture/read"))
            refresh = next(n for n, path in enumerate(paths) if path.endswith("/auth/refresh"))
            self.assertLess(read, refresh)

    def test_a_requested_refresh_ends_with_the_session_that_asked_for_it(self):
        for mode in ("refresh-after-logout", "refresh-after-cancel"):
            with self.subTest(mode=mode), MockServer() as server:
                result = self.probe(server, mode)
                self.assertTrue(result["requested"] and result["session"])
                self.assertEqual(self.count(server, "/auth/login"), 2)
                self.assertEqual(server.refresh_count, 0)

    def test_refresh_failure_returns_login_without_loop(self):
        for scenario in (
            "refresh-revoked",
            "refresh-ban",
            "refresh-limited",
            "refresh-no-cookie",
            "refresh-expiry",
            "refresh-identity",
            "refresh-unconfirmed",
        ):
            with self.subTest(scenario=scenario), MockServer(scenario) as server:
                result = self.probe(server, "refresh")
                self.assertTrue(result["initial"])
                self.assertFalse(result["session"])
                self.assertEqual(result["identity"], "")
                self.assertGreater(result["final_generation"], result["generation"])
                self.assertEqual(server.refresh_count, 1)

    def test_get_recovered_once_and_response_owned_by_context(self):
        with MockServer("api-recover") as server:
            result = self.probe(server, "api")
            self.assertTrue(result["session"] and result["concurrent_blocked"])
            self.assertEqual(result["status"], 200)
            self.assertEqual(result["response_generation"], result["generation"])
            self.assertEqual(server.refresh_count, 1)
            self.assertEqual(server.api_count, 2)
            self.assertEqual(server.requests[-1][2], "Auth=rotated-fixture-1")
        with MockServer("api-twice") as server:
            result = self.probe(server, "api")
            self.assertFalse(result["session"])
            self.assertEqual(server.refresh_count, 1)
            self.assertEqual(server.api_count, 2)

    def test_api_permission_and_rate_do_not_logout_or_repeat(self):
        for scenario, status in (("api-permission", 403), ("api-limited", 429)):
            with self.subTest(scenario=scenario), MockServer(scenario) as server:
                result = self.probe(server, "api")
                self.assertTrue(result["session"])
                self.assertEqual(result["status"], status)
                self.assertEqual(server.refresh_count, 0)
                self.assertEqual(server.api_count, 1)

    def test_api_ban_clears_identity(self):
        with MockServer("api-ban") as server:
            result = self.probe(server, "api")
            self.assertFalse(result["session"])
            self.assertEqual(result["identity"], "")
            self.assertEqual(server.refresh_count, 0)

    def test_session_reuse_flag_warns_without_ending_the_session(self):
        # connection_violation reports reuse detected earlier on the account;
        # the backend keeps it until the password changes and still authorises.
        for scenario, mode in (("refresh-violation", "refresh"), ("api-violation", "api")):
            with self.subTest(scenario=scenario), MockServer(scenario) as server:
                result = self.probe(server, mode)
                self.assertTrue(result["initial"])
                self.assertTrue(result["session"])
                self.assertTrue(result["violation"])
                self.assertEqual(result["identity"], "00000000-0000-4000-8000-000000000001")

    def test_logout_uses_rotated_cookie_and_handles_remote_failure(self):
        with MockServer("refresh-slow") as server:
            result = self.probe(server, "logout-refresh")
            self.assertTrue(result["logout_started"])
            self.assertFalse(result["session"])
            self.assertEqual(server.requests[-1][1], "/papo/auth/logout")
            self.assertEqual(server.requests[-1][2], "Auth=rotated-fixture-1")
            self.assertEqual(self.count(server, "/auth/whoami"), 1)
        with MockServer("logout-fail") as server:
            result = self.probe(server, "logout")
            self.assertTrue(result["logout_started"])
            self.assertFalse(result["session"])
            self.assertIn("não confirmada", result["message"])
            self.assertEqual(result["identity"], "")

    def test_short_expiry_automatically_renews_without_busy_loop(self):
        with MockServer("refresh-short") as server:
            result = self.probe(server, "automatic")
            self.assertTrue(result["session"])
            self.assertEqual(server.refresh_count, 2)

    def test_websocket_survives_rotation_and_uses_same_identity(self):
        with MockServer() as server:
            result = self.probe(server, "ws-refresh")
            self.assertTrue(result["ws_open"] and result["session"])
            self.assertEqual(server.refresh_count, 1)
            self.assertEqual(self.count(server, "/ws"), 1)

    def test_refresh_requests_share_the_global_budget(self):
        with MockServer() as server:
            result = self.probe(server, "rate")
            self.assertTrue(result["session"])
            self.assertEqual(server.refresh_count, 14)
            self.assertEqual(len(server.request_times), 31)
            self.assertGreaterEqual(server.request_times[-1] - server.request_times[0], 0.55)

    def test_context_switch_clears_cookie_and_changes_generation(self):
        with MockServer() as server:
            result = self.probe(server, "switch")
            self.assertTrue(result["session"])
            self.assertGreater(result["final_generation"], result["generation"])
            logins = [r for r in server.requests if r[1].endswith("/auth/login")]
            self.assertEqual([r[2] for r in logins], [None, None])


if __name__ == "__main__":
    test_main(
        1,
    )
