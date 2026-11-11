"""Verify a real protected ngrok endpoint without changing task data."""
import base64
import getpass
from http.cookiejar import CookieJar
from urllib.error import HTTPError
from urllib.parse import urlencode, urlsplit
from urllib.request import HTTPRedirectHandler, HTTPCookieProcessor, Request, build_opener
import json


class NoRedirect(HTTPRedirectHandler):
    def redirect_request(self, request, response, code, message, headers, new_url):
        # Keep the shared access password on the exact origin entered by the host.
        return None


def check_shared_demo(url, password_provider):
    url = url.strip().rstrip("/")
    address = urlsplit(url)
    if address.scheme != "https" or address.netloc != address.hostname or address.path or address.query or address.fragment:
        raise SystemExit("Enter the exact HTTPS origin, without a path or port.")
    # Check the gate before requesting its password.
    try:
        build_opener(NoRedirect()).open(Request(url + "/api/me", headers={"ngrok-skip-browser-warning": "1"}), timeout=15)
    except HTTPError as error:
        if error.code != 401:
            raise SystemExit(f"Expected an access gate, received HTTP {error.code}.") from None
    else:
        raise SystemExit("The shared endpoint is reachable without its access password.")
    password = password_provider()
    authorization = "Basic " + base64.b64encode(f"bountyboard:{password}".encode()).decode()
    for username in ("hostdemo", "clientdemo"):
        jar = CookieJar()
        browser = build_opener(NoRedirect(), HTTPCookieProcessor(jar))

        def request(path, data=None):
            headers = {"Authorization": authorization, "ngrok-skip-browser-warning": "1"}
            if data is not None:
                headers.update({
                    "Origin": url, "X-CSRFToken": next(cookie.value for cookie in jar if cookie.name == "csrftoken"),
                    "Content-Type": "application/x-www-form-urlencoded",
                })
            with browser.open(Request(
                url + path, data=urlencode(data).encode() if data is not None else None, headers=headers
            ), timeout=15) as response:
                return json.load(response)

        request("/api/me")
        request("/api/login", {"username": username, "password": "Password123!"})
        if request("/api/me")["user"]["username"] != username:
            raise SystemExit(f"{username} login failed.")
        if not all(cookie.secure for cookie in jar if cookie.name in {"csrftoken", "sessionid"}):
            raise SystemExit("The endpoint issued an insecure session or CSRF cookie.")
        request("/api/activity")
        request("/api/logout", {})
        if request("/api/me")["user"] is not None:
            raise SystemExit("Logout did not clear the session.")
        print(f"PASS: {username} login, activity, secure cookies, and logout")
    print("PASS: shared endpoint requires its access password")


def main():
    check_shared_demo(
        input("Shared HTTPS URL: "),
        lambda: getpass.getpass("Shared access password (username bountyboard): "),
    )


if __name__ == "__main__":
    main()
