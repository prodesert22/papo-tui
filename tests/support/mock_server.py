"""Controlled OpenAPI login fixtures. All accounts/cookies are synthetic."""

import json
from email.parser import BytesParser
from email.policy import default as email_policy
from datetime import datetime, timedelta, timezone
import base64
import hashlib
import threading
import socket
import traceback
import sys
from contextlib import ExitStack
from test_context import servers
import time
import websocket
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def spoiler_indexes(raw, count):
    """The attachments a spoiler_attachments field marks, as papo-backend#63
    reads it: absent, empty, null or [] marks none; anything but a JSON array
    of integers within the uploaded attachments is invalid (None)."""
    raw = (raw or "").strip()
    if raw in ("", "null"):
        return set()
    try:
        indexes = json.loads(raw)
    except ValueError:
        return None
    if not isinstance(indexes, list) or any(
        type(index) is not int or not 0 <= index < count for index in indexes
    ):
        return None
    return set(indexes)


def spoiler_name(name):
    """papo-backend#63 also marks a file whose stored name starts with SPOILER_."""
    name = (name or "").replace("\\", "/").rsplit("/", 1)[-1]
    name = "".join(c for c in name if ord(c) >= 32 and not 127 <= ord(c) < 160)
    return name.strip().startswith("SPOILER_")


class ChunkedBody:
    """Synthetic progressive response body for media streaming fixtures.

    With ``content_length=True`` the body is sent in the same progressive
    pieces but announces its total size instead of using chunked encoding.
    """

    def __init__(self, data, pieces=12, delay=0.3, hold=None, content_length=False):
        size = max(1, (len(data) + pieces - 1) // pieces)
        self.pieces = [data[offset : offset + size] for offset in range(0, len(data), size)]
        self.delay = delay
        self.hold = hold
        self.content_length = content_length
        self.started = None
        self.finished = None
        self.sent = 0


class HeldAnswer:
    """An answer MockServer.hold() keeps back, so a test decides what comes before it."""

    def __init__(self, method, suffix, seconds):
        self.method, self.suffix, self.seconds = method, suffix, seconds
        # Set once the server has handled the request and only its answer is missing.
        self.reached = threading.Event()
        self.released = threading.Event()

    def release(self):
        self.released.set()


class FixtureHTTPServer(ThreadingHTTPServer):
    """Propagate handler failures and bound shutdown, including active WS peers."""

    daemon_threads = True

    def __init__(self, *args):
        self.failures = []
        self.handlers = set()
        self.connections = set()
        self.guard = threading.Lock()
        super().__init__(*args)

    def handle_error(self, request, client_address):
        self.failures.append(traceback.format_exc())

    def process_request_thread(self, request, address):
        with self.guard:
            self.handlers.add(threading.current_thread())
            self.connections.add(request)
        try:
            super().process_request_thread(request, address)
        finally:
            with self.guard:
                self.handlers.discard(threading.current_thread())
                self.connections.discard(request)

    def finish_handlers(self):
        with self.guard:
            connections = list(self.connections)
            handlers = list(self.handlers)
        for connection in connections:
            try:
                connection.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            connection.close()
        deadline = time.monotonic() + 5
        for handler in handlers:
            handler.join(max(0, deadline - time.monotonic()))
        live = [handler for handler in handlers if handler.is_alive()]
        if live:
            frames = sys._current_frames()
            stacks = [
                "".join(traceback.format_stack(frames[handler.ident]))
                for handler in live
                if handler.ident in frames
            ]
            raise RuntimeError("Synthetic HTTP handler failed to stop:\n" + "\n".join(stacks))


class MockServer:
    def __init__(self, scenario="public", tls_context=None, secure_cookie=False, username="josé"):
        self.scenario = scenario
        self.username = username
        self.owner_id = "00000000-0000-4000-8000-000000000001"
        self.user_roles = []
        self.roles = []
        # Optional whoami "settings" ({"version", "config"}); omitted when None.
        self.user_settings = None
        self.session_cookie = "user-fixture"
        # Other accounts of this server, by username: {"id", "cookie"}. Each
        # signs in with the fixture password and keeps a session of its own.
        self.accounts = {}
        self.refresh_count = 0
        self.api_count = 0
        self.message_count = 0
        self.sent_messages = []
        self.multipart_types = []
        self.uploads = []
        self.message_received = threading.Event()
        self.send_release = threading.Event()  # Releases a held send-held POST.
        self.name = "Comunidade"
        self.cookie_max_age = None
        self.redirect_url = "/different"
        self.requests = []
        self.api_handler = None  # Optional read-only R5 fixture routes.
        self.request_times = []
        self.ws_controls = []
        self.ws_messages = []
        self.ws_connected = threading.Event()
        self.heartbeat_acknowledged = threading.Event()
        self.websocket_hook = None  # Optional controlled realtime fixture.
        self.message_hook = None
        self.stopping = threading.Event()
        self.holds = []  # Every HeldAnswer, whether its request came or not.
        self.holds_guard = threading.Lock()
        # Requests this fixture keeps waiting on purpose: {key: (event, deadline)}.
        self.withholding = {}
        self.withholding_guard = threading.Lock()
        self.client_cleanup = ExitStack()
        outer = self

        def other_account(cookie):
            """The username of the other account that cookie header signs in."""
            for username, account in outer.accounts.items():
                if cookie == "Auth=" + account["cookie"]:
                    return username
            return None

        def authorized(cookie):
            return cookie == "Auth=" + outer.session_cookie or other_account(cookie) is not None

        class Handler(BaseHTTPRequestHandler):
            def handle(self):
                try:
                    super().handle()
                except OSError:
                    pass  # Expected during cancellation and TLS rejection.

            def log_message(self, *_args):
                pass

            def respond(
                self,
                status,
                body=None,
                cookie=None,
                retry_after=None,
                content_type=None,
                location=None,
            ):
                outer.wait_for_release(self.command, self.path)
                if isinstance(body, ChunkedBody):
                    if body.hold is not None:
                        outer.withhold(15, body.hold)
                    self.send_response(status)
                    self.send_header("Content-Type", content_type or "application/octet-stream")
                    if body.content_length:
                        self.send_header(
                            "Content-Length", str(sum(len(piece) for piece in body.pieces))
                        )
                    else:
                        self.send_header("Transfer-Encoding", "chunked")
                    self.end_headers()
                    body.started = time.monotonic()
                    body.sent = 0
                    try:
                        for index, piece in enumerate(body.pieces):
                            if index:
                                outer.withhold(body.delay)
                            if body.content_length:
                                self.wfile.write(piece)
                            else:
                                self.wfile.write(b"%x\r\n" % len(piece) + piece + b"\r\n")
                            self.wfile.flush()
                            body.sent += len(piece)
                        if not body.content_length:
                            self.wfile.write(b"0\r\n\r\n")
                            self.wfile.flush()
                    except (BrokenPipeError, ConnectionResetError):
                        pass
                    finally:
                        body.finished = time.monotonic()
                    return
                if status >= 400:
                    body = {
                        "type": "https://papo.invalid/errors/test",
                        "title": "Request rejected",
                        "status": status,
                        **(body or {}),
                    }
                data = (
                    body
                    if isinstance(body, bytes)
                    else json.dumps(body).encode()
                    if body is not None
                    else b""
                )
                self.send_response(status)
                self.send_header("Content-Type", content_type or "application/json")
                self.send_header("Content-Length", str(len(data)))
                if cookie:
                    self.send_header(
                        "Set-Cookie",
                        f"Auth={cookie}; Path=/; HttpOnly; SameSite=Strict"
                        + ("; Secure" if secure_cookie else "")
                        + (
                            f"; Max-Age={outer.cookie_max_age}"
                            if outer.cookie_max_age is not None
                            else ""
                        ),
                    )
                if retry_after is not None:
                    self.send_header("Retry-After", retry_after)
                if location is not None:
                    self.send_header("Location", location)
                self.end_headers()
                try:
                    self.wfile.write(data)
                except (BrokenPipeError, ConnectionResetError):
                    pass

            def do_GET(self):
                outer.request_times.append(time.monotonic())
                outer.requests.append(("GET", self.path, self.headers.get("Cookie"), None))
                if outer.api_handler:
                    response = outer.api_handler("GET", self.path, None)
                    if response is not None:
                        self.respond(*response)
                        return
                if self.path.endswith("/ws"):
                    self.serve_websocket()
                elif self.path.endswith("/health"):
                    if outer.scenario in ("slow-health", "timeout"):
                        outer.withhold(
                            0.6 if outer.scenario == "slow-health" else 16, outer.stopping
                        )
                    if outer.scenario == "no-health":
                        self.respond(404)
                    elif outer.scenario == "unavailable":
                        self.respond(503)
                    elif outer.scenario == "health-limited":
                        self.respond(429, retry_after="1")
                    else:
                        self.respond(200)
                elif self.path.endswith("/server"):
                    if outer.scenario.startswith("limited") and len(outer.requests) == 1:
                        if outer.scenario == "limited-date":
                            from email.utils import formatdate

                            retry_after = formatdate(time.time() + 2.5, usegmt=True)
                        else:
                            retry_after = "1" if outer.scenario == "limited" else "malformed"
                        self.respond(429, retry_after=retry_after)
                        return
                    if outer.scenario == "slow":
                        outer.withhold(0.6)
                    if outer.scenario == "invalid":
                        self.respond(200, [])
                    elif outer.scenario == "oversized":
                        # Over the 4 MiB cap kept for a server object with its icon.
                        self.respond(200, {"name": "a" * (4 * 1024 * 1024), "public": True})
                    elif outer.scenario == "redirect":
                        self.send_response(302)
                        self.send_header("Location", outer.redirect_url)
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                    elif outer.scenario == "uninitialized":
                        self.respond(404)
                    elif outer.scenario == "missing-public":
                        self.respond(200, {"name": outer.name})
                    else:
                        self.respond(
                            200,
                            {
                                "id": "00000000-0000-4000-8000-000000000002",
                                "owner_id": outer.owner_id,
                                "name": outer.name,
                                "public": not outer.scenario.startswith("private"),
                            },
                        )
                elif self.path.endswith("/auth/whoami"):
                    whoami_count = sum(r[1].endswith("/auth/whoami") for r in outer.requests)
                    if outer.scenario == "ws-revoked" and whoami_count > 1:
                        # The scenario is a session refused while its WebSocket still
                        # acknowledges heartbeats. The refusal comes a second after an
                        # acknowledgement was sent: the client reads it some time after it
                        # arrives, and a refusal that came at once was acted on first, three
                        # times in three with the acknowledgement held back 0.3 s, and now
                        # and then on a busy machine without that.
                        outer.withhold(10, outer.heartbeat_acknowledged)
                        outer.withhold(1)
                    other = other_account(self.headers.get("Cookie"))
                    if other is not None:
                        self.respond(
                            200,
                            {
                                "id": outer.accounts[other]["id"],
                                "username": other,
                                "roles": [],
                                "connection_violation": False,
                            },
                        )
                    elif (
                        self.headers.get("Cookie") != "Auth=" + outer.session_cookie
                        or (outer.scenario == "ws-revoked" and whoami_count > 1)
                        or (outer.scenario == "refresh-unconfirmed" and outer.refresh_count)
                    ):
                        self.respond(401, {"title": "Unauthorized"})
                    else:
                        identity = {
                            "id": "wrong-id"
                            if outer.scenario == "refresh-identity" and outer.refresh_count
                            else "00000000-0000-4000-8000-000000000001",
                            "username": outer.username,
                            "roles": outer.user_roles,
                            # The backend keeps reporting reuse until the password changes.
                            "connection_violation": outer.scenario == "violation"
                            or (outer.scenario == "refresh-violation" and outer.refresh_count > 0),
                        }
                        if outer.user_settings is not None:
                            identity["settings"] = outer.user_settings
                        self.respond(200, identity)
                elif self.path.endswith("/roles"):
                    self.respond(200, {"roles": outer.roles})
                elif self.path.endswith("/channels"):
                    self.respond(
                        200,
                        {
                            "channels": [
                                {
                                    "id": "00000000-0000-4000-8000-000000000003",
                                    "name": "geral",
                                    "type": "text",
                                    "position": 1,
                                    "permissions": [],
                                },
                                {
                                    "id": "00000000-0000-4000-8000-000000000004",
                                    "name": "outro",
                                    "type": "text",
                                    "position": 2,
                                    "permissions": [],
                                },
                            ]
                        },
                    )
                elif self.path.endswith("/fixture/read"):
                    outer.api_count += 1
                    if outer.scenario == "api-twice" or (
                        outer.scenario == "api-recover" and outer.api_count == 1
                    ):
                        self.respond(401)
                    elif outer.scenario == "api-permission":
                        self.respond(403)
                    elif outer.scenario == "api-ban":
                        self.respond(403, {"type": "https://papo.invalid/errors/banned"})
                    elif outer.scenario == "api-limited":
                        self.respond(429, retry_after="1")
                    elif outer.scenario == "api-violation":
                        self.respond(200, {"connection_violation": True})
                    else:
                        self.respond(200, {"fixture": True})
                elif self.path.split("?")[0].endswith("/dms"):
                    self.respond(200, {"dms": []})
                elif self.path.split("?")[0].endswith("/notifications"):
                    self.respond(200, {"notifications": [], "has_more": False})
                else:
                    self.respond(404, {"title": "Not found"})

            def mutation_fixture(self):
                outer.request_times.append(time.monotonic())
                data = self.rfile.read(int(self.headers.get("Content-Length", 0)))
                body = json.loads(data) if data else None
                outer.requests.append((self.command, self.path, self.headers.get("Cookie"), body))
                response = (
                    outer.api_handler(self.command, self.path, body) if outer.api_handler else None
                )
                if response == "drop":
                    # Applied, but intentionally no HTTP response: uncertain.
                    self.close_connection = True
                    return
                self.respond(*(response if response is not None else (404, None)))

            do_PUT = mutation_fixture
            do_PATCH = mutation_fixture
            do_DELETE = mutation_fixture

            def do_POST(self):
                outer.request_times.append(time.monotonic())
                data = self.rfile.read(int(self.headers.get("Content-Length", 0)))
                if self.path.endswith("/messages"):
                    self.send_message_fixture(data)
                    return
                body = json.loads(data) if data else None
                cookie = self.headers.get("Cookie")
                outer.requests.append(("POST", self.path, cookie, body))
                if outer.api_handler:
                    response = outer.api_handler("POST", self.path, body)
                    if response == "drop":
                        # Applied, but intentionally no HTTP response: uncertain.
                        self.close_connection = True
                        return
                    if response is not None:
                        self.respond(*response)
                        return
                if self.path.endswith("/auth/login_server"):
                    if body == {"server_password": "Server!123"}:
                        self.respond(204, cookie="temporary-fixture")
                    else:
                        self.respond(401, {"title": "Bad server password"})
                elif self.path.endswith("/auth/register"):
                    if outer.scenario.startswith("private") and (
                        cookie != "Auth=temporary-fixture" or outer.scenario == "private-expired"
                    ):
                        self.respond(401, {"type": "https://papo.invalid/errors/unauthorized"})
                    elif outer.scenario == "register-conflict":
                        self.respond(409)
                    elif outer.scenario == "register-policy":
                        self.respond(400, {"detail": "Synthetic!123 must not appear"})
                    elif outer.scenario == "register-limited":
                        self.respond(429, retry_after="1")
                    else:
                        self.respond(
                            201,
                            {
                                "id": "00000000-0000-4000-8000-000000000001",
                                "username": body["username"],
                            },
                            cookie="untrusted-registration",
                        )
                elif self.path.endswith("/auth/refresh"):
                    outer.refresh_count += 1
                    if outer.scenario == "refresh-slow":
                        # Windows can oversleep 1ms g_usleep() calls by a full
                        # scheduler quantum, so leave enough time for the probe
                        # to switch channels while this refresh is outstanding.
                        outer.withhold(1.5)
                    other = other_account(cookie)
                    if other is not None:
                        # Rotates that account's cookie only.
                        outer.accounts[other]["cookie"] = "rotated-%s-%d" % (
                            outer.accounts[other]["id"][-4:],
                            outer.refresh_count,
                        )
                        expires = (datetime.now(timezone.utc) + timedelta(seconds=3600)).isoformat()
                        self.respond(
                            200,
                            {"connection": {"id": "connection-fixture", "expires_at": expires}},
                            cookie=outer.accounts[other]["cookie"],
                        )
                    elif cookie != "Auth=" + outer.session_cookie or outer.scenario in (
                        "refresh-revoked",
                        "ws-revoked",
                    ):
                        self.respond(401)
                    elif outer.scenario == "refresh-ban":
                        self.respond(403, {"type": "https://papo.invalid/errors/banned"})
                    elif outer.scenario == "refresh-limited":
                        self.respond(429, retry_after="1")
                    else:
                        expires = (
                            datetime.now(timezone.utc)
                            + timedelta(seconds=3 if outer.scenario == "refresh-short" else 3600)
                        ).isoformat()
                        if outer.scenario == "refresh-expiry":
                            expires = "2026-02-30T12:00:00Z"
                        new_cookie = None
                        if outer.scenario != "refresh-no-cookie":
                            outer.session_cookie = "rotated-fixture-" + str(outer.refresh_count)
                            new_cookie = outer.session_cookie
                        self.respond(
                            200,
                            {"connection": {"id": "connection-fixture", "expires_at": expires}},
                            cookie=new_cookie,
                        )
                elif self.path.endswith("/auth/login"):
                    if outer.scenario.startswith("private") and (
                        cookie != "Auth=temporary-fixture" or outer.scenario == "private-expired"
                    ):
                        self.respond(401, {"type": "https://papo.invalid/errors/unauthorized"})
                    elif outer.scenario == "rejected":
                        self.respond(401, {"detail": "Synthetic!123 must not appear in UI"})
                    elif (
                        isinstance(body, dict)
                        and body.get("username") in outer.accounts
                        and body == {"username": body["username"], "password": "Synthetic!123"}
                    ):
                        account = outer.accounts[body["username"]]
                        self.respond(
                            200,
                            {
                                "user": {"id": account["id"], "username": body["username"]},
                                "connection_violation": False,
                            },
                            cookie=account["cookie"],
                        )
                    elif body != {"username": outer.username, "password": "Synthetic!123"}:
                        self.respond(401, {"title": "Bad credentials"})
                    else:
                        outer.session_cookie = "user-fixture"
                        self.respond(
                            200,
                            {
                                "user": {
                                    "id": "00000000-0000-4000-8000-000000000001",
                                    "username": outer.username,
                                },
                                "connection_violation": outer.scenario == "violation",
                            },
                            cookie=None if outer.scenario == "no-cookie" else "user-fixture",
                        )
                elif self.path.endswith("/auth/logout"):
                    self.respond(503 if outer.scenario == "logout-fail" else 204, cookie="")
                else:
                    self.respond(404)

            def send_message_fixture(self, data):
                cookie = self.headers.get("Cookie")
                content_type = self.headers.get("Content-Type", "")
                outer.multipart_types.append(content_type)
                try:
                    parsed = BytesParser(policy=email_policy).parsebytes(
                        ("Content-Type: " + content_type + "\r\nMIME-Version: 1.0\r\n\r\n").encode()
                        + data
                    )
                    body, uploads = {}, []
                    for part in parsed.iter_parts():
                        name = part.get_param("name", header="content-disposition")
                        if name == "attachments":
                            uploads.append(
                                {
                                    "name": part.get_filename(),
                                    "mime": part.get_content_type(),
                                    "data": part.get_payload(decode=True),
                                }
                            )
                        else:
                            body[name] = part.get_payload(decode=True).decode("utf-8")
                except (ValueError, UnicodeError, TypeError):
                    self.respond(400)
                    return
                outer.requests.append(("POST", self.path, cookie, body))
                outer.uploads.append(uploads)
                outer.message_count += 1
                outer.message_received.set()
                if (
                    not content_type.startswith("multipart/form-data;")
                    or not {"channel_id", "content"} <= set(body)
                    or set(body) - {"channel_id", "content", "reply_to", "spoiler_attachments"}
                ):
                    self.respond(400)
                    return
                spoilers = spoiler_indexes(body.get("spoiler_attachments"), len(uploads))
                if spoilers is None:
                    self.respond(400)
                    return
                if not authorized(cookie):
                    self.respond(401)
                    return
                scenario = outer.scenario
                if scenario == "send-delayed":
                    outer.withhold(0.3, outer.stopping)
                if scenario == "send-held":
                    outer.withhold(10, outer.send_release)
                codes = {
                    "send-validation": 400,
                    "send-auth": 401,
                    "send-forbidden": 403,
                    "send-missing": 404,
                    "send-limited": 429,
                    "send-server": 500,
                }
                if scenario in codes:
                    self.respond(
                        codes[scenario], retry_after="1" if scenario == "send-limited" else None
                    )
                    return
                message = {
                    "id": f"00000000-0000-4000-8000-{outer.message_count:012x}",
                    "channel_id": body["channel_id"],
                    "author_id": "00000000-0000-4000-8000-000000000001",
                    "content": body["content"],
                    "created_at": datetime.now(timezone.utc).isoformat(),
                    "edited_at": None,
                    "reply_to": body.get("reply_to"),
                    "attachments": [
                        {
                            "id": f"00000000-0000-4000-8000-{5000 + i:012x}",
                            "original_file_name": upload["name"],
                            "mime_type": upload["mime"],
                            "size_bytes": len(upload["data"]),
                            "spoiler": i in spoilers or spoiler_name(upload["name"]),
                        }
                        for i, upload in enumerate(uploads)
                    ],
                    "embeds": [],
                }
                outer.sent_messages.append(message)
                if outer.message_hook:
                    outer.message_hook(message)
                if scenario == "send-cancel":
                    outer.withhold(until=outer.stopping)
                if scenario == "send-timeout":
                    outer.withhold(16, outer.stopping)
                if scenario == "send-drop" or (
                    scenario == "send-drop-once" and outer.message_count == 1
                ):
                    self.close_connection = True
                    return  # Created, but intentionally no HTTP response.
                if scenario == "send-invalid":
                    self.respond(201, {"id": message["id"]})
                elif scenario == "send-wrong-channel":
                    self.respond(201, {**message, "channel_id": "wrong-channel"})
                elif scenario == "send-wrong-author":
                    self.respond(201, {**message, "author_id": "wrong-account"})
                else:
                    self.respond(201, message)

            def serve_websocket(self):
                if outer.scenario == "ws-slow":
                    outer.withhold(0.6)
                if outer.scenario == "ws-unauthorized" or not authorized(
                    self.headers.get("Cookie")
                ):
                    self.respond(401)
                    return
                if outer.scenario == "ws-limited":
                    self.respond(429, retry_after="1")
                    return
                if outer.scenario == "ws-redirect":
                    self.send_response(302)
                    self.send_header("Location", "/different/ws")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                if outer.scenario == "ws-http-overflow":
                    self.respond(400, {"detail": "a" * (64 * 1024)})
                    return
                key = self.headers.get("Sec-WebSocket-Key", "")
                accept = base64.b64encode(
                    hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()
                ).decode()
                self.protocol_version = "HTTP/1.1"
                try:
                    self.send_response(101)
                    self.send_header("Upgrade", "websocket")
                    self.send_header("Connection", "Upgrade")
                    self.send_header("Sec-WebSocket-Accept", accept)
                    if outer.scenario == "ws-header-overflow":
                        for _ in range(20):
                            self.send_header("X-Fixture", "a" * 4096)
                    self.end_headers()
                except OSError:
                    return  # The client can cancel while the mock is delayed.
                connection = websocket.WebSocket(skip_utf8_validation=True)
                connection.sock = self.connection
                connection.connected = True
                outer.ws_connected.set()
                self.connection.settimeout(0.2)

                def send(data, opcode=websocket.ABNF.OPCODE_TEXT, fin=1):
                    frame = websocket.ABNF.create_frame(data, opcode, fin)
                    frame.mask_value = 0
                    connection.send_frame(frame)

                try:
                    if outer.websocket_hook:
                        outer.websocket_hook(connection, send)
                    if outer.scenario == "ws-invalid":
                        send('{"type":"heartbeat_ack","type":"presence_sync"}')
                    elif outer.scenario == "ws-invalid-utf8":
                        send(b'{"type":"\xff"}')
                    elif outer.scenario == "ws-binary":
                        send(b"{}", websocket.ABNF.OPCODE_BINARY)
                    elif outer.scenario == "ws-overflow":
                        send("a" * (128 * 1024 + 1))
                    elif outer.scenario == "ws-queue":
                        for _ in range(40):
                            send('{"type":"presence_sync","members":[]}')
                    elif outer.scenario == "ws-stall-fragment":
                        send('{"type":', fin=0)
                    elif outer.scenario == "ws-close":
                        send(b"\x03\xe8", websocket.ABNF.OPCODE_CLOSE)
                    elif outer.scenario == "ws-fragments":
                        # A contract-shaped message, fragmented inside UTF-8,
                        # with an interleaved control frame and a large frame.
                        message = {
                            "type": "message",
                            "id": "00000000-0000-4000-8000-000000000003",
                            "channel_id": "00000000-0000-4000-8000-000000000004",
                            "author_id": "00000000-0000-4000-8000-000000000001",
                            "created_at": "2026-10-12T12:00:00Z",
                            "content": "á" * 8192,
                        }
                        data = json.dumps(message, ensure_ascii=False).encode()
                        split = data.index("á".encode()) + 1
                        send(data[:split], fin=0)
                        send(b"probe", websocket.ABNF.OPCODE_PING)
                        send(data[split : split + 17], websocket.ABNF.OPCODE_CONT, fin=0)
                        send(data[split + 17 :], websocket.ABNF.OPCODE_CONT)
                    else:
                        send('{"type":"presence_sync","members":[]}')
                    if outer.scenario == "ws-disconnect":
                        return
                    while not outer.stopping.is_set():
                        try:
                            frame = connection.recv_frame()
                        except websocket.WebSocketTimeoutException:
                            continue
                        if frame.opcode == websocket.ABNF.OPCODE_CLOSE:
                            outer.ws_controls.append(("close", frame.data))
                            if outer.scenario != "ws-close":
                                send(frame.data, websocket.ABNF.OPCODE_CLOSE)
                            return
                        if frame.opcode == websocket.ABNF.OPCODE_PONG:
                            outer.ws_controls.append(("pong", frame.data))
                        elif frame.opcode == websocket.ABNF.OPCODE_TEXT:
                            event = json.loads(frame.data)
                            outer.ws_messages.append(event)
                            if event.get("type") == "heartbeat" and outer.scenario not in (
                                "ws-no-ack",
                                "ws-stall-fragment",
                                "ws-close",
                            ):
                                send('{"type":"heartbeat_ack"}')
                                outer.heartbeat_acknowledged.set()
                except (OSError, ValueError, websocket.WebSocketException):
                    pass
                finally:
                    connection.connected = False
                    outer.ws_connected.clear()

        self.handler_class = Handler
        self.tls_context = tls_context
        self.server = FixtureHTTPServer(("127.0.0.1", 0), Handler)
        self.secure = tls_context is not None
        if tls_context:
            self.server.socket = tls_context.wrap_socket(self.server.socket, server_side=True)
        self.thread = threading.Thread(
            target=lambda: self.server.serve_forever(poll_interval=0.01), daemon=True
        )
        servers.append(self)

    @property
    def url(self):
        return f"{'https' if self.secure else 'http'}://127.0.0.1:{self.server.server_port}/papo"

    def __enter__(self):
        self.thread.start()
        return self

    def hold(self, method, suffix, seconds=15):
        """Keep back the next answer to this method and path ending, query excluded.

        Other answers are sent as usual. Wait for ``reached`` on what it returns, then call
        ``release()``. A test that does neither in time fails instead of going on as if the
        answer had only been slow.
        """
        held = HeldAnswer(method, suffix, seconds)
        with self.holds_guard:
            self.holds.append(held)
        return held

    def withhold(self, seconds=None, until=None):
        """Keep the request being handled waiting on purpose: for seconds, or until the event
        until is set, whichever comes first. Returns whether until was set.

        The synchronized harness waits for the program to finish what it started, except for
        the answers a fixture keeps back like this: the test decides when those come. A wait
        stops counting the moment until is set, before this thread wakes, so a test that
        releases an answer and then reads always waits for the program to show it."""
        event = until if until is not None else threading.Event()
        key = object()
        deadline = None if seconds is None else time.monotonic() + seconds
        with self.withholding_guard:
            self.withholding[key] = (event, deadline)
        try:
            return event.wait(seconds)
        finally:
            with self.withholding_guard:
                del self.withholding[key]

    @property
    def withheld(self):
        """How many requests this fixture is keeping waiting on purpose right now."""
        now = time.monotonic()
        with self.withholding_guard:
            return sum(
                not event.is_set() and (deadline is None or now < deadline)
                for event, deadline in self.withholding.values()
            )

    def wait_for_release(self, method, path):
        path = path.partition("?")[0]
        with self.holds_guard:
            held = next(
                (
                    item
                    for item in self.holds
                    if not item.reached.is_set()
                    and item.method == method
                    and path.endswith(item.suffix)
                ),
                None,
            )
            if held is None:
                return
            held.reached.set()
        if not self.withhold(held.seconds, held.released):
            raise AssertionError(f"{method} {path} was held for {held.seconds} s and not released")

    def release_answers(self):
        """Let every held answer go, and hold none from now on."""
        with self.holds_guard:
            for held in self.holds:
                held.release()
            self.holds.clear()

    def power_off(self):
        """Stop listening and drop every connection, like a stopped backend:
        new connections are refused until power_on."""
        if hasattr(self, "disconnect"):
            self.disconnect()
        self.release_answers()
        self.server.shutdown()
        self.server.finish_handlers()
        self.server.server_close()
        self.thread.join(timeout=5)

    def power_on(self):
        """Listen again on the same port, keeping the fixture's state."""
        failures = self.server.failures
        self.server = FixtureHTTPServer(("127.0.0.1", self.server.server_port), self.handler_class)
        self.server.failures = failures
        if self.tls_context:
            self.server.socket = self.tls_context.wrap_socket(self.server.socket, server_side=True)
        self.thread = threading.Thread(
            target=lambda: self.server.serve_forever(poll_interval=0.01), daemon=True
        )
        self.thread.start()

    def __exit__(self, *_args):
        try:
            # Clients must complete their close handshake while HTTP/WS is
            # still served, before the fixture tears down active handlers.
            self.client_cleanup.close()
        finally:
            self.stopping.set()
            self.release_answers()
            self.server.shutdown()
            try:
                self.server.finish_handlers()
            finally:
                self.server.server_close()
                self.thread.join(timeout=5)
        if self.thread.is_alive():
            raise RuntimeError("Synthetic HTTP server failed to stop")
        if self.server.failures and not _args[0]:
            raise AssertionError(
                "Synthetic HTTP handler failed:\n" + "\n".join(self.server.failures)
            )
