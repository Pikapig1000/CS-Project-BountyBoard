#!/usr/bin/env python3
"""Build and exercise messaging against disposable copies of the C++ application's database."""
import concurrent.futures
from http.cookiejar import CookieJar
import json
import os
import secrets
from pathlib import Path
import shutil
import socket
import sqlite3
import subprocess
import tempfile
import time
import unittest
from urllib.error import HTTPError
from urllib.parse import urlencode
from urllib.request import HTTPCookieProcessor, Request, build_opener
from uuid import uuid4

PROJECT = Path(__file__).resolve().parents[1]


class Browser:
    def __init__(self, base):
        self.base = base
        self.opener = build_opener(HTTPCookieProcessor(CookieJar()))

    def call(self, path, data=None, method=None, headers=None):
        request_headers = {"Origin": self.base}
        request_headers.update(headers or {})
        request_headers = {key: value for key, value in request_headers.items() if value is not None}
        if data is not None:
            request_headers["Content-Type"] = "application/x-www-form-urlencoded"
        request = Request(
            self.base + path, data=urlencode(data).encode() if data is not None else None,
            method=method, headers=request_headers,
        )
        try:
            response = self.opener.open(request, timeout=10)
        except HTTPError as error:
            response = error
        with response:
            return response.status, json.load(response)

    def login(self, username):
        # Read the current prototype's documented seed credential without duplicating it in this test.
        import re
        source = (PROJECT / "backend/src/main.cpp").read_text()
        password = re.search(r'insertUser\(db, "hostdemo", "Demo Host", "([^"]+)"', source)[1]
        status, _ = self.call("/api/login", {"username": username, "password": password})
        assert status == 200


class MessagingTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temporary = tempfile.TemporaryDirectory(prefix="bounty-messaging-")
        cls.root = Path(cls.temporary.name) / "app"
        cls.key_file = Path(cls.temporary.name) / "message.key"
        cls.key_file.write_text(secrets.token_hex(32) + "\n")
        cls.key_file.chmod(0o600)
        (cls.root / "backend/src").mkdir(parents=True)
        (cls.root / "database").mkdir()
        (cls.root / "data").mkdir()
        for name in ("CMakeLists.txt", "index.html", "app.js", "messaging.js", "style.css"):
            shutil.copy2(PROJECT / name, cls.root / name)
        for name in ("main.cpp", "messaging.h", "message_crypto.h"):
            shutil.copy2(PROJECT / "backend/src" / name, cls.root / "backend/src" / name)
        shutil.copy2(PROJECT / "database/schema.sql", cls.root / "database/schema.sql")
        shutil.copytree(PROJECT / "database/migrations", cls.root / "database/migrations")
        subprocess.run(["cmake", "-S", str(cls.root), "-B", str(cls.root / "build")], check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["cmake", "--build", str(cls.root / "build"), "-j2"], check=True, stdout=subprocess.DEVNULL)

        subprocess.run([str(cls.root / "build/bounty_board_server"), "--migrate-messages"], check=True,
                       env={**os.environ, "BB_MESSAGE_KEY_FILE": str(cls.key_file)}, stdout=subprocess.DEVNULL)
        cls.fixture = Path(cls.temporary.name) / "demo-fixture.db"
        with sqlite3.connect(cls.root / "data/bountyboard.db") as source, sqlite3.connect(cls.fixture) as target:
            source.backup(target)

    @classmethod
    def tearDownClass(cls):
        cls.temporary.cleanup()

    def start(self, automatic_home=None):
        with socket.socket() as probe:
            probe.bind(("127.0.0.1", 0))
            port = probe.getsockname()[1]
        self.base = "http://127.0.0.1:" + str(port)
        environment = {**os.environ, "PORT": str(port), "BB_MESSAGE_KEY_FILE": str(self.key_file)}
        if automatic_home is not None:
            environment.pop("BB_MESSAGE_KEY_FILE", None)
            environment.update(HOME=str(automatic_home), USERPROFILE=str(automatic_home))
        self.log = tempfile.TemporaryFile()
        self.server = subprocess.Popen(
            [str(self.root / "build/bounty_board_server")],
            env=environment, stdout=self.log, stderr=self.log,
        )
        self.host = Browser(self.base)
        for _ in range(60):
            try:
                if self.host.call("/api/health")[0] == 200:
                    break
            except OSError:
                if self.server.poll() is not None:
                    self.log.seek(0)
                    self.fail(self.log.read().decode())
                time.sleep(.1)
        else:
            self.fail("Test server did not start")
        self.host.login("hostdemo")
        self.client = Browser(self.base)
        self.client.login("clientdemo")
        self.other = Browser(self.base)
        self.other.login("noah")

    def stop(self):
        self.server.terminate()
        try:
            self.server.wait(timeout=5)
        except subprocess.TimeoutExpired:
            self.server.kill()
            self.server.wait()
        self.log.close()

    def setUp(self):
        for path in (self.root / "data").glob("bountyboard.db*"):
            path.unlink()
        shutil.copy2(self.fixture, self.root / "data/bountyboard.db")
        self.start()

    def tearDown(self):
        self.stop()

    def db(self):
        return sqlite3.connect(self.root / "data/bountyboard.db")

    def assignment(self, accepted=True):
        title = "Messaging test " + uuid4().hex[:8]
        status, result = self.host.call("/api/tasks", {
            "title": title, "description": "An isolated test task for context messaging.",
            "category": "Misc", "budget": "10", "payment_method": "Cash", "work_mode": "remote",
        })
        self.assertEqual(status, 201, result)
        task = result["taskId"]
        self.assertEqual(self.client.call("/api/tasks/" + str(task) + "/apply", {})[0], 201)
        application = next(row for row in self.host.call("/api/activity")[1]["applications"] if row["title"] == title)
        if not accepted:
            return task, application["applicationId"], None
        self.assertEqual(self.host.call("/api/applications/" + str(application["applicationId"]) + "/decision", {"decision": "accepted"})[0], 200)
        row = next(row for row in self.host.call("/api/activity")[1]["tasks"] if row["id"] == task)
        return task, application["applicationId"], row["contextId"]

    def allow(self, context, sender=None, recipient=None):
        sender, recipient = sender or self.host, recipient or self.client
        url = "/api/message-contexts/" + context
        self.assertEqual(sender.call(url + "/request", {})[0], 200)
        self.assertEqual(recipient.call(url + "/decision", {"decision": "accepted"})[0], 200)
        return url

    def test_cancel_and_withdraw_preserve_messaging_eligibility(self):
        task, application, _ = self.assignment(False)
        self.assertEqual(self.client.call("/api/applications/" + str(application) + "/withdraw", {})[0], 200)
        self.assertEqual(self.host.call("/api/applications/" + str(application) + "/decision", {"decision": "accepted"})[0], 403)
        self.assertEqual(self.host.call("/api/tasks/" + str(task) + "/cancel", {})[0], 200)
        self.assertFalse(any(row["taskId"] == task for row in self.client.call("/api/message-contexts")[1]["contexts"]))
        active_task, active_application, context = self.assignment()
        self.assertEqual(self.host.call("/api/tasks/" + str(active_task) + "/cancel", {})[0], 400)
        self.assertEqual(self.client.call("/api/applications/" + str(active_application) + "/withdraw", {})[0], 400)
        url = self.allow(context)
        self.assertEqual(self.host.call(url + "/messages", {
            "body": "Active assignment still allows messaging", "client_message_id": uuid4().hex,
        })[0], 201)

    def test_consent_membership_and_context_isolation(self):
        task, application, _ = self.assignment(False)
        self.assertFalse(any(row["taskId"] == task for row in self.host.call("/api/message-contexts")[1]["contexts"]))
        self.host.call("/api/applications/" + str(application) + "/decision", {"decision": "accepted"})
        context = next(row["contextId"] for row in self.host.call("/api/activity")[1]["tasks"] if row["id"] == task)
        url = "/api/message-contexts/" + context
        send = {"body": "Hello", "client_message_id": uuid4().hex}
        self.assertEqual(self.host.call(url + "/messages", send)[0], 403)
        self.host.call(url + "/request", {})
        self.assertEqual(self.host.call(url + "/decision", {"decision": "accepted"})[0], 403)
        self.assertTrue(self.client.call(url)[1]["context"]["incomingRequest"])
        for action, data in (("", None), ("/messages", None), ("/request", {}), ("/decision", {"decision": "accepted"})):
            self.assertEqual(self.other.call(url + action, data)[0], 404)
        self.assertEqual(self.client.call(url + "/request", {})[1]["context"]["requestState"], "pending")
        self.assertEqual(self.client.call(url + "/messages", send)[0], 403)
        self.client.call(url + "/decision", {"decision": "accepted"})
        self.assertEqual(self.host.call(url + "/messages", send)[0], 201)
        second = self.assignment()[2]
        self.assertNotEqual(context, second)
        self.assertEqual(self.client.call("/api/message-contexts/" + second + "/messages")[1]["messages"], [])

    def test_concurrent_requests_and_duplicate_sends(self):
        context = self.assignment()[2]
        url = "/api/message-contexts/" + context
        with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            responses = list(pool.map(lambda browser: browser.call(url + "/request", {}), (self.host, self.client)))
        self.assertEqual([response[0] for response in responses], [200, 200])
        with self.db() as db:
            self.assertEqual(db.execute("SELECT COUNT(*) FROM context_events WHERE context_id=? AND event_type='requested'", (context,)).fetchone()[0], 1)
        recipient = self.host if self.host.call(url)[1]["context"]["incomingRequest"] else self.client
        recipient.call(url + "/decision", {"decision": "accepted"})
        message = {"body": "A retry-safe message", "client_message_id": uuid4().hex}
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            results = list(pool.map(lambda _: self.host.call(url + "/messages", message), range(4)))
        self.assertTrue(all(status in (200, 201) for status, _ in results), results)
        self.assertEqual(len({result["message"]["messageId"] for _, result in results}), 1)
        self.assertEqual(self.host.call(url + "/messages", {**message, "body": "Changed"})[0], 409)

    def test_decline_cooldown_and_client_initiation(self):
        context = self.assignment()[2]
        url = "/api/message-contexts/" + context
        self.client.call(url + "/request", {})
        self.host.call(url + "/decision", {"decision": "declined"})
        self.assertEqual(self.client.call(url + "/request", {})[0], 429)
        self.assertEqual(self.client.call(url + "/messages", {"body": "No", "client_message_id": uuid4().hex})[0], 403)
        with self.db() as db:
            db.execute("UPDATE message_contexts SET decided_at=strftime('%Y-%m-%dT%H:%M:%fZ','now','-61 seconds') WHERE context_id=?", (context,))
        self.assertEqual(self.client.call(url + "/request", {})[0], 200)
        self.assertEqual(self.host.call(url + "/decision", {"decision": "accepted"})[0], 200)

    def test_history_reads_pagination_and_validation(self):
        context = self.assignment()[2]
        url = self.allow(context)
        message = {"body": "<script>text stays plain</script> 🌱", "client_message_id": uuid4().hex}
        status, result = self.host.call(url + "/messages", message)
        self.assertEqual(status, 201)
        first_id = result["message"]["messageId"]
        self.assertTrue(result["message"]["createdAt"].endswith("Z"))
        self.assertEqual(self.client.call("/api/message-contexts")[1]["unreadCount"], 1)
        self.client.call(url + "/messages")
        self.assertEqual(self.client.call("/api/message-contexts")[1]["unreadCount"], 1)
        self.assertEqual(self.client.call(url + "/read", {"message_id": first_id})[0], 200)
        self.assertEqual(self.client.call("/api/message-contexts")[1]["unreadCount"], 0)
        # Age rate-limit fixtures without needing a test-only encryption path in the server.
        with self.db() as db:
            trigger = db.execute("SELECT sql FROM sqlite_master WHERE name='immutable_message_update'").fetchone()[0]
            db.execute("DROP TRIGGER immutable_message_update")
        try:
            for number in range(64):
                with self.db() as db:
                    db.execute("UPDATE messages SET created_at=strftime('%Y-%m-%dT%H:%M:%fZ','now','-61 seconds')")
                self.assertEqual(self.host.call(url + "/messages", {
                    "body": "History " + str(number), "client_message_id": uuid4().hex,
                })[0], 201)
        finally:
            with self.db() as db:
                db.execute(trigger)
        result = self.client.call(url + "/messages")[1]
        self.assertEqual(len(result["messages"]), 50)
        self.assertTrue(result["hasOlder"])
        earliest = result["messages"][0]["messageId"]
        older = self.client.call(url + "/messages?before=" + str(earliest))[1]
        self.assertEqual(len(older["messages"]), 15)
        self.assertFalse(older["hasOlder"])
        self.assertTrue(self.client.call(url + "/messages?after=0")[1]["hasMore"])
        for suffix in ("?after=-1", "?before=0", "?after=99999999999999999999999", "?before=1&after=0"):
            self.assertEqual(self.client.call(url + "/messages" + suffix)[0], 400)
        other_context = self.assignment()[2]
        self.assertEqual(self.client.call("/api/message-contexts/" + other_context + "/read", {"message_id": first_id})[0], 400)
        for body in ("", "   ", "x" * 4001, "\\x00"):
            data = {"body": body, "client_message_id": uuid4().hex}
            if body == "\\x00":
                data["body"] = chr(0)
            self.assertEqual(self.client.call(url + "/messages", data)[0], 400)
        self.assertEqual(self.client.call(url + "/messages", {"body": "Valid", "client_message_id": "short"})[0], 400)

    def test_snapshot_and_records_are_read_only(self):
        context = self.assignment()[2]
        url = self.allow(context)
        before = self.host.call(url)[1]["context"]["taskTitle"]
        self.host.call(url + "/messages", {"body": "Saved evidence", "client_message_id": uuid4().hex})
        with self.db() as db:
            db.execute("UPDATE tasks SET title='Updated task' WHERE id=(SELECT task_id FROM message_contexts WHERE context_id=?)", (context,))
        self.assertEqual(self.host.call(url)[1]["context"]["taskTitle"], before)
        with self.db() as db:
            for sql in (
                "UPDATE messages SET body_ciphertext='changed' WHERE context_id=?",
                "DELETE FROM messages WHERE context_id=?",
                "UPDATE message_contexts SET task_title='changed' WHERE context_id=?",
                "DELETE FROM message_contexts WHERE context_id=?",
                "DELETE FROM context_events WHERE context_id=?",
            ):
                with self.assertRaises(sqlite3.IntegrityError):
                    db.execute(sql, (context,))
        for method in ("PATCH", "DELETE"):
            self.assertEqual(self.host.call(url + "/messages", method=method)[0], 405)

    def test_completion_keeps_history_and_closes_sending(self):
        task, _, context = self.assignment()
        url = self.allow(context)
        message = {"body": "Finished", "client_message_id": uuid4().hex}
        saved = self.host.call(url + "/messages", message)[1]["message"]
        for browser in (self.host, self.client):
            self.assertEqual(browser.call("/api/tasks/" + str(task) + "/complete", {})[0], 200)
        self.assertTrue(self.host.call(url)[1]["context"]["readOnly"])
        self.assertEqual(self.client.call(url + "/messages")[1]["messages"][0]["body"], "Finished")
        self.assertEqual(self.host.call(url + "/messages", message)[1]["message"]["messageId"], saved["messageId"])
        self.assertEqual(self.host.call(url + "/messages", {"body": "Late", "client_message_id": uuid4().hex})[0], 409)
        self.assertEqual(self.host.call(url + "/request", {})[0], 409)

    def test_origins_rate_limit_logout_and_disabled_accounts(self):
        context = self.assignment()[2]
        url = self.allow(context)
        for origin in (None, "null", "https://untrusted.example"):
            self.assertEqual(self.host.call(url + "/request", {}, headers={"Origin": origin})[0], 403)
        for number in range(20):
            self.assertEqual(self.host.call(url + "/messages", {"body": str(number), "client_message_id": uuid4().hex})[0], 201)
        self.assertEqual(self.host.call(url + "/messages", {"body": "Too fast", "client_message_id": uuid4().hex})[0], 429)
        self.host.call("/api/logout", {})
        self.assertEqual(self.host.call(url + "/messages")[0], 401)
        with self.db() as db:
            db.execute("UPDATE users SET enabled=0 WHERE username='clientdemo'")
        self.assertEqual(self.client.call("/api/message-contexts")[0], 401)

    def test_failed_send_rolls_back_and_can_be_retried(self):
        context = self.assignment()[2]
        url = self.allow(context)
        data = {"body": "Transactional send", "client_message_id": uuid4().hex}
        with self.db() as db:
            db.execute("CREATE TRIGGER fail_message_context_update BEFORE UPDATE OF updated_at ON message_contexts "
                       "BEGIN SELECT RAISE(ABORT, 'Simulated write failure'); END")
        self.assertEqual(self.host.call(url + "/messages", data)[0], 500)
        self.assertEqual(self.client.call(url + "/messages")[1]["messages"], [])
        with self.db() as db:
            db.execute("DROP TRIGGER fail_message_context_update")
        self.assertEqual(self.host.call(url + "/messages", data)[0], 201)
        self.assertEqual(len(self.client.call(url + "/messages")[1]["messages"]), 1)

    def test_offline_recipient_receives_saved_messages(self):
        context = self.assignment()[2]
        url = self.allow(context)
        self.assertEqual(self.client.call("/api/logout", {})[0], 200)
        for text in ("Are you available tomorrow?", "The task starts at ten."):
            self.assertEqual(self.host.call(url + "/messages", {
                "body": text, "client_message_id": uuid4().hex,
            })[0], 201)
        self.client.login("clientdemo")
        self.assertEqual(self.client.call("/api/message-contexts")[1]["unreadCount"], 2)
        messages = self.client.call(url + "/messages")[1]["messages"]
        self.assertEqual([row["body"] for row in messages],
                         ["Are you available tomorrow?", "The task starts at ten."])
        self.assertLess(messages[0]["messageId"], messages[1]["messageId"])

    def test_unicode_boundaries_and_literal_text_round_trip(self):
        url = self.allow(self.assignment()[2])
        for body in ("🌱" * 4000, "<img src=x onerror=alert(1)> ' OR 1=1; --\nHello\t世界"):
            status, result = self.host.call(url + "/messages", {
                "body": body, "client_message_id": uuid4().hex,
            })
            self.assertEqual(status, 201)
            self.assertEqual(result["message"]["body"], body)
        for body in ("🌱" * 4001, "hidden" + chr(1) + "control"):
            self.assertEqual(self.host.call(url + "/messages", {
                "body": body, "client_message_id": uuid4().hex,
            })[0], 400)
        self.assertEqual(len(self.client.call(url + "/messages")[1]["messages"]), 2)

    def test_read_position_never_moves_backwards(self):
        url = self.allow(self.assignment()[2])
        ids = []
        for number in range(3):
            ids.append(self.host.call(url + "/messages", {
                "body": str(number), "client_message_id": uuid4().hex,
            })[1]["message"]["messageId"])
        self.assertEqual(self.client.call(url + "/read", {"message_id": ids[2]})[0], 200)
        self.assertEqual(self.client.call(url + "/read", {"message_id": ids[0]})[0], 200)
        self.assertEqual(self.client.call("/api/message-contexts")[1]["unreadCount"], 0)
        self.assertEqual(self.client.call(url + "/read", {"message_id": 999999})[0], 400)

    def assert_startup_rejected(self, key_file=None, automatic_home=None):
        environment = {**os.environ, "PORT": "0"}
        environment.pop("BB_MESSAGE_KEY_FILE", None)
        home=automatic_home or (self.key_file.parent / "missing-home")
        environment.update(HOME=str(home), USERPROFILE=str(home))
        if key_file is not None:
            environment["BB_MESSAGE_KEY_FILE"] = str(key_file)
        result = subprocess.run([str(self.root / "build/bounty_board_server")], env=environment,
                                capture_output=True, timeout=5)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"Database initialization failed", result.stderr)

    def test_automatic_key_creation_reuse_and_loss_protection(self):
        home = self.key_file.parent / "automatic-home"
        default_key = home / ".config/bountyboard/message.key"
        self.stop()
        for path in (self.root / "data").glob("bountyboard.db*"):
            path.unlink()
        try:
            self.start(automatic_home=home)
            self.assertTrue(default_key.is_file())
            original_key = default_key.read_bytes()
            self.assertEqual(len(original_key.strip()), 64)
            if os.name != "nt":
                self.assertEqual(default_key.stat().st_mode & 0o777, 0o600)
                self.assertEqual(default_key.parent.stat().st_mode & 0o777, 0o700)
            context = self.assignment()[2]
            url = self.allow(context)
            self.assertEqual(self.host.call(url + "/messages", {
                "body": "Automatic setup preserves messages", "client_message_id": uuid4().hex,
            })[0], 201)
            self.stop()
            self.start(automatic_home=home)
            self.assertEqual(default_key.read_bytes(), original_key)
            self.assertEqual(self.client.call(url + "/messages")[1]["messages"][0]["body"],
                             "Automatic setup preserves messages")
            self.stop()
            default_key.unlink()
            self.assert_startup_rejected(automatic_home=home)
            self.assertFalse(default_key.exists(), "A lost database key must never be regenerated")
            for wrong in (secrets.token_hex(32).encode() + b"\n", b"malformed key\n"):
                default_key.write_bytes(wrong)
                default_key.chmod(0o600)
                self.assert_startup_rejected(automatic_home=home)
                self.assertEqual(default_key.read_bytes(), wrong)
            default_key.write_bytes(original_key)
            default_key.chmod(0o600)
            self.start(automatic_home=home)
            self.assertEqual(self.client.call(url + "/messages")[1]["messages"][0]["body"],
                             "Automatic setup preserves messages")
        finally:
            self.stop()
            for path in (self.root / "data").glob("bountyboard.db*"):
                path.unlink()
            shutil.copy2(self.fixture, self.root / "data/bountyboard.db")
            self.start()

    def test_encrypted_storage_and_unique_nonces(self):
        context = self.assignment()[2]
        url = self.allow(context)
        plaintext = "Private correspondence " + uuid4().hex
        for _ in range(2):
            self.assertEqual(self.host.call(url + "/messages", {
                "body": plaintext, "client_message_id": uuid4().hex,
            })[0], 201)
        with self.db() as db:
            columns = {row[1] for row in db.execute("PRAGMA table_info(messages)")}
            self.assertNotIn("body", columns)
            encrypted = [row[0] for row in db.execute(
                "SELECT body_ciphertext FROM messages WHERE context_id=?", (context,))]
            self.assertTrue(all(body.startswith("v1:") for body in encrypted))
            self.assertNotEqual(encrypted[0].split(":")[1], encrypted[1].split(":")[1])
            self.assertNotEqual(encrypted[0], encrypted[1])
            db.execute("PRAGMA wal_checkpoint(TRUNCATE)")
        for path in (self.root / "data").glob("bountyboard.db*"):
            self.assertNotIn(plaintext.encode(), path.read_bytes())
            self.assertNotIn(self.key_file.read_text().strip().encode(), path.read_bytes())
        self.assertEqual([row["body"] for row in self.client.call(url + "/messages")[1]["messages"]],
                         [plaintext, plaintext])

    def test_wrong_missing_and_unsafe_keys_fail_closed(self):
        url = self.allow(self.assignment()[2])
        secret = "Correct key still works " + uuid4().hex
        self.host.call(url + "/messages", {"body": secret, "client_message_id": uuid4().hex})
        self.assert_startup_rejected()
        missing = self.key_file.parent / "missing.key"
        self.assert_startup_rejected(missing)
        self.assertFalse(missing.exists())
        candidate = self.key_file.parent / "invalid.key"
        for value in ("too short", "z" * 64, secrets.token_hex(32)):
            candidate.write_text(value + "\n")
            candidate.chmod(0o600)
            self.assert_startup_rejected(candidate)
        if os.name != "nt":
            candidate.write_text(self.key_file.read_text())
            candidate.chmod(0o644)
            self.assert_startup_rejected(candidate)
            candidate.chmod(0o600)
            link = self.key_file.parent / "key-link"
            link.symlink_to(self.key_file)
            self.assert_startup_rejected(link)
            link.unlink()
        candidate.unlink()
        self.assertEqual(self.client.call(url + "/messages")[1]["messages"][0]["body"], secret)

    def test_tampering_and_ciphertext_reassignment_are_rejected(self):
        context = self.assignment()[2]
        url = self.allow(context)
        data = {"body": "Authenticated text", "client_message_id": uuid4().hex}
        message = self.host.call(url + "/messages", data)[1]["message"]
        other_context = self.assignment()[2]
        with self.db() as db:
            stored = db.execute("SELECT body_ciphertext,sender_id FROM messages WHERE message_id=?",
                                (message["messageId"],)).fetchone()
            client_id = db.execute("SELECT id FROM users WHERE username='clientdemo'").fetchone()[0]
            trigger = db.execute("SELECT sql FROM sqlite_master WHERE name='immutable_message_update'").fetchone()[0]
            db.execute("DROP TRIGGER immutable_message_update")
        original = {"body_ciphertext": stored[0], "client_message_id": data["client_message_id"],
                    "context_id": context, "sender_id": stored[1]}
        attacks = [("body_ciphertext", stored[0][:-1] + ("0" if stored[0][-1] != "0" else "1")),
                   ("client_message_id", uuid4().hex), ("sender_id", client_id),
                   ("context_id", other_context)]
        try:
            for column, changed in attacks:
                with self.subTest(column=column):
                    with self.db() as db:
                        db.execute("UPDATE messages SET " + column + "=? WHERE message_id=?",
                                   (changed, message["messageId"]))
                    target = other_context if column == "context_id" else context
                    status, result = self.client.call("/api/message-contexts/" + target + "/messages")
                    self.assertEqual(status, 500)
                    self.assertNotIn(data["body"], json.dumps(result))
                    with self.db() as db:
                        db.execute("UPDATE messages SET " + column + "=? WHERE message_id=?",
                                   (original[column], message["messageId"]))
        finally:
            with self.db() as db:
                db.execute(trigger)
        self.assertEqual(self.client.call(url + "/messages")[1]["messages"][0]["body"], data["body"])

    def make_legacy_messages(self, context, messages):
        # Deliberately reconstruct the preceding plaintext schema in the disposable fixture.
        with self.db() as db:
            sender = db.execute("SELECT id FROM users WHERE username='hostdemo'").fetchone()[0]
            db.execute("DROP TABLE messages")
            db.execute("CREATE TABLE messages(message_id INTEGER PRIMARY KEY AUTOINCREMENT, "
                       "context_id TEXT NOT NULL, sender_id INTEGER NOT NULL, client_message_id TEXT NOT NULL, "
                       "body TEXT NOT NULL CHECK(length(body) BETWEEN 1 AND 4000), created_at TEXT NOT NULL, "
                       "UNIQUE(context_id,sender_id,client_message_id))")
            for message in messages:
                db.execute("INSERT INTO messages VALUES(?,?,?,?,?,?)", (
                    message["messageId"], context, sender, message["clientMessageId"],
                    message["body"], message["createdAt"]))
            db.execute("UPDATE sqlite_sequence SET seq=9000 WHERE name='messages'")
            db.execute("DROP TABLE message_encryption")

    def test_plaintext_migration_preserves_history_and_removes_residue(self):
        context = self.assignment()[2]
        url = self.allow(context)
        messages = []
        for body in ("Legacy private text " + uuid4().hex, "v1:This is legacy plaintext, not ciphertext 🌱"):
            messages.append(self.host.call(url + "/messages", {
                "body": body, "client_message_id": uuid4().hex,
            })[1]["message"])
        self.client.call(url + "/read", {"message_id": messages[0]["messageId"]})
        self.stop()
        self.make_legacy_messages(context, messages)
        with self.db() as db:
            db.execute("PRAGMA wal_checkpoint(TRUNCATE)")
        self.assertIn(messages[0]["body"].encode(), (self.root / "data/bountyboard.db").read_bytes())
        self.start()
        self.assertEqual(self.host.call(url + "/messages")[1]["messages"], messages)
        self.assertEqual(self.client.call("/api/message-contexts")[1]["unreadCount"], 1)
        with self.db() as db:
            self.assertEqual(db.execute("SELECT cleanup_pending FROM message_encryption").fetchone()[0], 0)
        for path in (self.root / "data").glob("bountyboard.db*"):
            for message in messages:
                self.assertNotIn(message["body"].encode(), path.read_bytes())
        status, result = self.host.call(url + "/messages", {
            "body": "After migration", "client_message_id": uuid4().hex,
        })
        self.assertEqual(status, 201)
        self.assertGreater(result["message"]["messageId"], 9000)
        self.assertEqual(self.host.call(url + "/messages", {
            "body": messages[0]["body"], "client_message_id": messages[0]["clientMessageId"],
        })[0], 200)
        self.stop()
        self.start()
        self.assertEqual(len(self.client.call(url + "/messages")[1]["messages"]), 3)

    def test_migration_failure_rolls_back_plaintext_table(self):
        context = self.assignment()[2]
        url = self.allow(context)
        message = self.host.call(url + "/messages", {
            "body": "Rollback preserves history", "client_message_id": uuid4().hex,
        })[1]["message"]
        self.stop()
        self.make_legacy_messages(context, [message])
        with self.db() as db:
            # Fail after encrypted rows have been copied and the plaintext table replaced.
            db.execute("CREATE TABLE message_encryption(singleton INTEGER PRIMARY KEY, key_check TEXT NOT NULL, cleanup_pending INTEGER NOT NULL)")
            db.execute("CREATE TRIGGER fail_key_marker BEFORE INSERT ON message_encryption "
                       "BEGIN SELECT RAISE(ABORT,'Injected migration failure'); END")
        self.assert_startup_rejected(self.key_file)
        with self.db() as db:
            self.assertEqual(db.execute("SELECT body FROM messages").fetchone()[0], message["body"])
            self.assertEqual(db.execute("SELECT COUNT(*) FROM message_encryption").fetchone()[0], 0)
            self.assertIsNone(db.execute("SELECT name FROM sqlite_master WHERE name='messages_encrypted_migration'").fetchone())
            db.execute("DROP TRIGGER fail_key_marker")
        self.start()
        self.assertEqual(self.client.call(url + "/messages")[1]["messages"][0]["body"], message["body"])

    def test_encrypted_backup_restore_requires_original_key(self):
        context = self.assignment()[2]
        url = self.allow(context)
        self.host.call(url + "/messages", {"body": "Backup recovery", "client_message_id": uuid4().hex})
        backup = self.key_file.parent / "encrypted-backup.db"
        with self.db() as source, sqlite3.connect(backup) as target:
            source.backup(target)
        self.stop()
        for path in (self.root / "data").glob("bountyboard.db*"):
            path.unlink()
        shutil.copy2(backup, self.root / "data/bountyboard.db")
        self.assert_startup_rejected()
        self.start()
        self.assertEqual(self.client.call(url + "/messages")[1]["messages"][0]["body"], "Backup recovery")
        backup.unlink()

    def test_legacy_backfill_and_restart_persistence(self):
        legacy = self.host.call("/api/message-contexts")[1]["contexts"]
        self.assertEqual(len(legacy), 1)
        self.assertTrue(legacy[0]["readOnly"])
        self.assertFalse(self.host.call("/api/message-contexts/" + legacy[0]["contextId"] + "/messages")[1]["messages"])
        context = self.assignment()[2]
        url = self.allow(context)
        self.host.call(url + "/messages", {"body": "Survives restart", "client_message_id": uuid4().hex})
        self.stop()
        self.start()
        self.assertEqual(self.client.call(url + "/messages")[1]["messages"][0]["body"], "Survives restart")
        self.assertEqual(len(self.host.call("/api/message-contexts")[1]["contexts"]), 2)


if __name__ == "__main__":
    unittest.main(verbosity=2)
