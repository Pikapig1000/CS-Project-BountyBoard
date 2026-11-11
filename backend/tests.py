from concurrent.futures import ThreadPoolExecutor
from threading import Barrier

from django.db import close_old_connections, connection
from django.test import Client, TransactionTestCase, override_settings

from .models import Application, AuthAttempt, Review, Task, User


@override_settings(LOCAL=True, SECURE_SSL_REDIRECT=False)
class MarketplaceTests(TransactionTestCase):
    def setUp(self):
        self.host = User.objects.create(username="host", role="host", display_name="Host")
        self.first = User.objects.create(username="first", role="client", display_name="First")
        self.second = User.objects.create(username="second", role="client", display_name="Second")
        self.task = Task.objects.create(
            host=self.host, title="A task", description="Help needed", category="Misc", budget="12.34"
        )

    def browser(self, user):
        client = Client()
        client.force_login(user)
        return client

    def concurrently(self, *requests):
        start = Barrier(len(requests), timeout=10)

        def post(args):
            browser, url, data = args
            close_old_connections()
            try:
                start.wait()
                return browser.post(url, data).status_code
            finally:
                connection.close()

        with ThreadPoolExecutor(max_workers=len(requests)) as pool:
            return list(pool.map(post, requests))

    def test_competing_acceptances_and_simultaneous_completion(self):
        first_client, second_client = self.browser(self.first), self.browser(self.second)
        apply_url = f"/api/tasks/{self.task.pk}/apply"
        self.assertEqual(first_client.post(apply_url).status_code, 201)
        self.assertEqual(second_client.post(apply_url).status_code, 201)
        applications = list(self.task.applications.order_by("pk"))
        requests = [
            (self.browser(self.host), f"/api/applications/{item.pk}/decision", {"decision": "accepted"})
            for item in applications
        ]
        self.assertCountEqual(self.concurrently(*requests), [200, 409])
        accepted = self.task.applications.get(status="accepted")
        self.assertEqual(self.task.applications.filter(status="rejected").count(), 1)
        self.task.refresh_from_db()
        self.assertEqual(self.task.assigned_client_id, accepted.client_id)

        complete_url = f"/api/tasks/{self.task.pk}/complete"
        winner = self.browser(accepted.client)
        self.assertEqual(self.concurrently(
            (self.browser(self.host), complete_url, {}), (winner, complete_url, {})
        ), [200, 200])
        self.task.refresh_from_db()
        self.assertEqual(self.task.status, "completed")
        self.assertTrue(self.task.host_completed and self.task.client_completed)
        response = winner.post("/api/reviews", {
            "taskId": self.task.pk, "reviewedUsername": self.host.username, "rating": 5, "comment": "<b>Great</b>"
        })
        self.assertEqual(response.status_code, 201)
        self.assertEqual(Review.objects.get(task=self.task).rating, 5)
        self.assertEqual(winner.get("/api/users/host").json()["reviews"][0]["comment"], "<b>Great</b>")

    def test_failed_assignment_rolls_back_application_changes(self):
        first = Application.objects.create(task=self.task, client=self.first)
        second = Application.objects.create(task=self.task, client=self.second)

        def fail_task_update(execute, sql, params, many, context):
            if sql.startswith("UPDATE `backend_task`"):
                raise RuntimeError("Simulated write failure")
            return execute(sql, params, many, context)

        browser = self.browser(self.host)
        with connection.execute_wrapper(fail_task_update), self.assertRaises(RuntimeError):
            browser.post(f"/api/applications/{first.pk}/decision", {"decision": "accepted"})
        first.refresh_from_db()
        second.refresh_from_db()
        self.task.refresh_from_db()
        self.assertEqual((first.status, second.status, self.task.status), ("pending", "pending", "open"))

    def test_unauthorized_actions_and_disabled_session(self):
        client = self.browser(self.first)
        application = Application.objects.create(task=self.task, client=self.second)
        self.assertEqual(client.post(f"/api/applications/{application.pk}/decision", {"decision": "accepted"}).status_code, 403)
        self.assertEqual(client.post(f"/api/tasks/{self.task.pk}/complete").status_code, 403)
        self.assertEqual(client.post("/api/tasks").status_code, 403)
        User.objects.filter(pk=self.first.pk).update(is_active=False)
        self.assertEqual(client.get("/api/activity").status_code, 401)

    def test_csrf_and_throttle(self):
        client = Client(enforce_csrf_checks=True)
        client.get("/api/me")
        self.assertEqual(client.post("/api/login").status_code, 403)
        headers = {"X-CSRFToken": client.cookies["csrftoken"].value}
        self.assertEqual(client.post("/api/login", headers=headers).status_code, 400)
        AuthAttempt.objects.update(count=12)
        self.assertEqual(client.post("/api/login", headers=headers).status_code, 429)

    def test_registration_hashes_password_and_accepts_valid_task(self):
        browser = Client()
        password = "a long unique passphrase"
        result = browser.post("/api/register", {
            "username": "NewHost", "displayName": "New Host", "role": "host", "password": password,
        })
        self.assertEqual(result.status_code, 201)
        account = User.objects.get(username="newhost")
        self.assertTrue(account.password.startswith("argon2$"))
        self.assertTrue(account.check_password(password))
        task = {"title": "New task", "description": "Description", "budget": "19.99"}
        self.assertEqual(browser.post("/api/tasks", task).status_code, 201)
        self.assertEqual(browser.post("/api/tasks", {**task, "budget": "NaN"}).status_code, 400)
        self.assertEqual(browser.get("/api/tasks").json()["tasks"][0]["budget"], "19.99")


@override_settings(LOCAL=True, SECURE_SSL_REDIRECT=False)
class DemoSeedTests(TransactionTestCase):
    def test_repeat_seed_preserves_task_progress_and_accounts(self):
        from django.core.management import call_command

        call_command("seed_demo", verbosity=0)
        host = User.objects.get(username="hostdemo")
        client = User.objects.get(username="clientdemo")
        self.assertTrue(host.check_password("Password123!"))
        self.assertTrue(client.check_password("Password123!"))
        password_hash = host.password
        original_ids = set(Task.objects.values_list("id", flat=True))
        task = Task.objects.get(demo_key="sample-v1-yard")
        task.status = "assigned"
        task.assigned_client = client
        task.save()
        call_command("seed_demo", verbosity=0)
        task.refresh_from_db()
        host.refresh_from_db()
        self.assertEqual(task.status, "assigned")
        self.assertEqual(task.assigned_client_id, client.id)
        self.assertEqual(host.password, password_hash)
        self.assertEqual(set(Task.objects.values_list("id", flat=True)), original_ids)
        self.assertEqual(Application.objects.count(), 3)

    @override_settings(LOCAL=False)
    def test_public_environment_rejects_sample_data(self):
        from django.core.management import call_command
        from django.core.management.base import CommandError

        with self.assertRaises(CommandError):
            call_command("seed_demo")
        self.assertFalse(User.objects.exists())


@override_settings(
    LOCAL=True, SHARED_DEMO=True, DEMO_URL="https://team.ngrok-free.dev",
    ALLOWED_HOSTS=["team.ngrok-free.dev"], CSRF_TRUSTED_ORIGINS=["https://team.ngrok-free.dev"],
    SESSION_COOKIE_SECURE=True, CSRF_COOKIE_SECURE=True, SECURE_SSL_REDIRECT=True,
    SECURE_SSL_HOST="team.ngrok-free.dev", SECURE_PROXY_SSL_HEADER=("HTTP_X_FORWARDED_PROTO", "https"),
)
class SharedDemoTests(TransactionTestCase):
    def browser(self, address="198.51.100.10"):
        return Client(
            enforce_csrf_checks=True, HTTP_HOST="team.ngrok-free.dev",
            HTTP_X_FORWARDED_PROTO="https", HTTP_X_BB_CLIENT_IP=address,
        )

    def test_secure_demo_login_origin_logout_and_host_checks(self):
        from django.core.management import call_command

        call_command("seed_demo", verbosity=0)
        host_browser, client_browser = self.browser(), self.browser("198.51.100.11")
        for browser, username in ((host_browser, "hostdemo"), (client_browser, "clientdemo")):
            response = browser.get("/api/me")
            self.assertEqual(response.status_code, 200)
            self.assertTrue(response.cookies["csrftoken"]["secure"])
            headers = {
                "X-CSRFToken": browser.cookies["csrftoken"].value,
                "Origin": "https://team.ngrok-free.dev",
            }
            response = browser.post("/api/login", {"username": username, "password": "Password123!"}, headers=headers)
            self.assertEqual(response.status_code, 200)
            self.assertTrue(response.cookies["sessionid"]["secure"])
            self.assertEqual(browser.get("/api/activity").status_code, 200)
            self.assertEqual(browser.get("/api/me").json()["user"]["username"], username)

        task = Task.objects.get(demo_key="sample-v1-yard")
        response = client_browser.post(
            f"/api/tasks/{task.pk}/apply",
            headers={"Origin": "https://team.ngrok-free.dev", "X-CSRFToken": client_browser.cookies["csrftoken"].value},
        )
        self.assertEqual(response.status_code, 201)
        self.assertEqual(host_browser.get("/api/activity").json()["counts"]["pendingApplications"], 2)
        headers = {
            "Origin": "https://team.ngrok-free.dev",
            "X-CSRFToken": host_browser.cookies["csrftoken"].value,
        }
        self.assertEqual(host_browser.post("/api/logout", headers=headers).status_code, 200)
        self.assertIsNone(host_browser.get("/api/me").json()["user"])
        self.assertIsNotNone(client_browser.get("/api/me").json()["user"])
        self.assertEqual(client_browser.post("/api/logout", headers={
            "Origin": "https://untrusted.example", "X-CSRFToken": client_browser.cookies["csrftoken"].value,
        }).status_code, 403)
        self.assertEqual(client_browser.get("/api/me", HTTP_HOST="untrusted.example").status_code, 400)

    def test_forwarded_client_addresses_have_separate_throttle_buckets(self):
        first, second = self.browser(), self.browser("198.51.100.11")
        for browser in (first, second):
            browser.get("/api/me")
            response = browser.post("/api/login", headers={
                "Origin": "https://team.ngrok-free.dev", "X-CSRFToken": browser.cookies["csrftoken"].value,
            })
            self.assertEqual(response.status_code, 400)
        self.assertEqual(AuthAttempt.objects.count(), 2)
