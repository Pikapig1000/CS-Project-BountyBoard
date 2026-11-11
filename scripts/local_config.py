"""Generate persistent credentials for the local Compose demo."""
import json
import os
from pathlib import Path
import re
import secrets
import tempfile


def stored_secret(path, expected=None):
    path.parent.mkdir(parents=True, exist_ok=True)
    if not path.exists():
        value = expected or secrets.token_hex(32)
        # Link a complete file into place so an interrupted write cannot leave
        # a partial credential that is silently reused on the next start.
        with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as temporary:
            temporary.write(value.encode())
            temporary_path = Path(temporary.name)
        try:
            temporary_path.chmod(0o444)
            try:
                os.link(temporary_path, path)
            except FileExistsError:
                pass
        finally:
            temporary_path.unlink()
    value = path.read_text().strip()
    if not re.fullmatch(r"[a-f0-9]{64}", value):
        raise RuntimeError(f"Invalid local credential file: {path}")
    if expected is not None and value != expected:
        raise RuntimeError("Local database credentials disagree. Restore the matching config volumes.")
    return value


def write_tunnel_config(tunnel):
    gate_password = stored_secret(tunnel / "share_password")
    policy = {
        "on_http_request": [{"actions": [
            {"type": "basic-auth", "config": {"credentials": [f"bountyboard:{gate_password}"]}},
            {"type": "remove-headers", "config": {
                "headers": ["x-bb-client-ip", "x-forwarded-proto"],
            }},
            {"type": "add-headers", "config": {"headers": {
                "x-bb-client-ip": "${conn.client_ip}", "x-forwarded-proto": "https",
            }}},
        ]}],
    }
    with tempfile.NamedTemporaryFile(dir=tunnel, delete=False) as temporary:
        temporary.write(json.dumps(policy).encode())
        policy_path = Path(temporary.name)
    policy_path.chmod(0o444)
    policy_path.replace(tunnel / "policy.json")


def main():
    app = Path("/run/app-config")
    database = Path("/run/db-config")
    stored_secret(database / "root_password")
    stored_secret(database / "setup_password")
    runtime_password = stored_secret(database / "runtime_password")
    stored_secret(app / "db_password", runtime_password)
    stored_secret(app / "secret_key")
    write_tunnel_config(Path("/run/tunnel-config"))
    print("Local demo credentials are ready.")


if __name__ == "__main__":
    main()
