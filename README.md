# BountyBoard

BountyBoard is a task marketplace. Hosts post tasks, clients apply, the host accepts one applicant, and both people confirm completion before reviewing each other.

The browser still uses plain HTML, CSS, and JavaScript. Django handles sign-in, session cookies, and the API. MySQL holds live accounts, tasks, applications, and reviews. Django schema migrations live in `backend/migrations/`. The legacy SQLite database and INI files are migration inputs and backups.

## Quick demo setup

Install and start [Docker Desktop](https://docs.docker.com/desktop/) once. On Linux, Docker Engine with the Compose plugin also works. From the repository folder, run:

```bash
docker compose up --build -d --wait
```

The first start downloads the software, generates private local credentials, creates the MySQL database, applies the schema, and seeds the demo. It can take several minutes. When the command succeeds, open [BountyBoard](http://127.0.0.1:5000).

Sign in as `hostdemo` or `clientdemo` with `Password123!`. Use a normal window for one account and a private window for the other. The demo includes seven tasks, including pending, assigned, and completed examples.

Stop the demo with `docker compose down`. Run the start command again to resume with the same database and test progress. Docker stores the database and generated credentials in named volumes. Keep those volumes together when backing them up.

To update after pulling new code, use the same start command. It rebuilds the app and applies new schema migrations. The demo seed runs automatically only when the database has no users. To deliberately add missing sample tasks later, run `docker compose run --rm setup python manage.py seed_demo`.

If setup fails, run `docker compose logs --tail=100` to see the error. If port 5000 is occupied, create a local `.env` file containing `BB_PORT=5001`, rerun the start command, and open `http://127.0.0.1:5001`.

This Compose setup is for local demos. It publishes the site on the laptop's loopback address and keeps MySQL inside the Docker network. Each teammate gets their own database.

## Share a demo with ngrok

Create an [ngrok account](https://dashboard.ngrok.com/signup). Install and start Docker as described above, then copy `.env.example` to `.env`. Fill in `NGROK_URL` with your account's HTTPS dev domain and `NGROK_AUTHTOKEN` with your account's authtoken from the ngrok dashboard. Keep this file private.

Start the shared demo with:

```bash
docker compose -f compose.yaml -f compose.share.yaml up --build -d --wait
```

Get the separate team access password with:

```bash
docker compose run --rm --no-deps config python scripts/show_share_access.py
```

Share your HTTPS URL and these access credentials with your teammates. Their browser first asks for the access username `bountyboard` and the generated access password. After that, sign in to BountyBoard as `hostdemo` or `clientdemo` with `Password123!`. Your authtoken is for the host's ngrok connection.

All devices using your link share this demo database. Keep your laptop awake, connected, and running Docker during testing. In shared mode, use the HTTPS URL to access BountyBoard. The local HTTP address redirects to it. ngrok's free browser notice may appear before the site.

The shared configuration allows your exact hostname, trusts its HTTPS origin, enables secure cookies, and sets a separate sign-in throttle bucket for each forwarded client address. ngrok applies the access gate and replaces the forwarded scheme and client-address headers. This proxy trust is intended for the included tunnel setup with the app bound to loopback on the host.

After starting, verify the actual public link with this command. It asks for the URL and access password, then checks that the access gate is enforced and both demo accounts can sign in, read Activity, and sign out:

```bash
docker compose exec web python scripts/check_shared_demo.py
```

Also test with two devices: post a task as the host, request it as the client, accept it in Activity, and have both users confirm completion.

To stop the shared demo:

```bash
docker compose -f compose.yaml -f compose.share.yaml down
```

To return to a local demo, stop the shared demo first, then use the regular `docker compose up --build -d --wait` command. The saved database is reused.

## Manual local setup

Use these steps if you prefer to install Python and MySQL directly on your machine.

From the repository root, follow the steps below. Each teammate creates their own MySQL database and credentials. The repository includes schema migrations and a demo seed. Private databases, credentials, and Python environments are excluded from Git.

Use Python 3.10+ and MySQL 8.0.16+ with InnoDB. On Ubuntu, the Python environment and MySQL driver build require `python3-venv python3-dev build-essential pkg-config libmysqlclient-dev`. If you’re running MySQL on this Ubuntu machine, install and start it first. Skip this step if you already have a MySQL server.

```bash
sudo apt install mysql-server python3-venv python3-dev build-essential pkg-config libmysqlclient-dev
sudo systemctl enable --now mysql
```

```bash
python3 -m venv .venv
source .venv/bin/activate
pip install -r requirements.txt
```

Open MySQL as an administrator with `sudo mysql` on a fresh Ubuntu installation. Run the following SQL at the `mysql>` prompt, then enter `exit` to return to Bash. Replace the example password with a generated one.

```sql
CREATE DATABASE bountyboard CHARACTER SET utf8mb4;
CREATE USER 'bountyboard_setup'@'127.0.0.1' IDENTIFIED BY 'replace-with-generated-password';
GRANT ALL PRIVILEGES ON bountyboard.* TO 'bountyboard_setup'@'127.0.0.1';

CREATE USER 'bountyboard'@'127.0.0.1' IDENTIFIED BY 'replace-with-a-different-password';
GRANT SELECT, INSERT, UPDATE, DELETE ON bountyboard.* TO 'bountyboard'@'127.0.0.1';
```

Set the database credentials in the same shell where you’ll run Django. `BB_DB_PASSWORD` is the password for the MySQL account selected by `BB_DB_USER`. The demo website password is set separately by `seed_demo`. `BB_DB_NAME`, `BB_DB_HOST`, and `BB_DB_PORT` default to `bountyboard`, `127.0.0.1`, and `3306`. For a local MySQL Unix socket, use its absolute path as `BB_DB_HOST`. Keep the same secret key across app restarts.

```bash
export BB_LOCAL=1
export BB_SECRET_KEY="$(openssl rand -hex 32)"
export BB_DB_USER=bountyboard_setup
read -rsp 'MySQL setup password: ' BB_DB_PASSWORD; echo
export BB_DB_PASSWORD
python manage.py migrate
```

### Demo seed for local testing

After creating the MySQL database and configuring credentials, run these commands to prepare the database and seed the demo accounts and sample tasks:

```bash
export BB_LOCAL=1
python manage.py migrate
python manage.py seed_demo
```

The demo seed creates seven sample tasks, including a pending application, an assigned task, and a completed task ready for reviews. It creates or resets `hostdemo` and `clientdemo` with the password `Password123!`. Repeating the seed preserves existing sample task progress and avoids duplicates.

Start the local website with:

```bash
python manage.py runserver 127.0.0.1:5000
```

Each teammate's local database holds their own test progress. Starting the app and logging in reuse the existing database. To import legacy data, complete the import below before running the demo seed.

### Optional import from an older installation

Skip this section for a fresh teammate setup using the demo seed. The old database is a private input supplied by its owner.

1. Stop the legacy app and make a private backup of its SQLite database and editable files. If any INI edits have yet to be synchronized, run the legacy app on an isolated copy and reconcile the resulting SQLite snapshot before using it as the import input. Preserve the original backup.
2. Import into an empty MySQL marketplace database. The importer opens the source read-only, preserves record IDs and relationships, checks row counts, and rolls back if validation or writing fails.

   ```bash
   python manage.py import_legacy data/bountyboard.db
   ```

3. Compare the imported assignments, completion states, and reviews with the source before cutover. Imported accounts start with unusable passwords because the old system stored plaintext passwords in editable files. Set a new password for each real account with `python manage.py changepassword USERNAME`. Keep the legacy data private. If real passwords were stored there, treat those passwords as exposed.

For local testing, run `python manage.py seed_demo` after importing, or run it directly on a fresh database. It creates or resets `hostdemo` and `clientdemo` to `Password123!` and stores Argon2id hashes. The demo logins are local-only. It also creates seven sample tasks across the categories, including a pending application, an assigned task, and a completed task ready for reviews. Repeating the command adds missing samples and preserves progress on existing samples.

```bash
export BB_DB_USER=bountyboard
read -rsp 'MySQL app password: ' BB_DB_PASSWORD; echo
export BB_DB_PASSWORD
python manage.py runserver 127.0.0.1:5000
```

### Verification

With the virtual environment active and the database environment variables set, run:

```bash
python manage.py check
python manage.py makemigrations --check --dry-run
python manage.py test backend
```

The test command creates and removes a separate `test_bountyboard` database. Use a test MySQL account authorized for that database. For the browser dialog regression check, install Node.js and run `node tests/dialog_regression.cjs`.

Open [BountyBoard locally](http://127.0.0.1:5000). With the demo logins seeded, run `bash tests/api_smoke.sh` against the local server. For the transaction and security tests, run `python manage.py test backend` with a MySQL account authorized to create and drop the disposable Django test database. Use a separate MySQL test instance or grant that account rights on `test_bountyboard` only.

## Public deployment

- Leave `BB_LOCAL` unset. Set `BB_ALLOWED_HOSTS` to the public hostname and use a stable, secret `BB_SECRET_KEY`. Run migrations with the setup account and run the web process with the limited app account.
- Run Gunicorn behind an HTTPS reverse proxy. Bind Gunicorn to loopback or a private socket accessible only to that proxy. At the proxy, replace any incoming `X-Forwarded-Proto` and `X-BB-Client-IP` values with the actual scheme and trusted client address. Enforce a 32 KiB request-body limit and request timeouts there. Django uses these headers for HTTPS detection and sign-in throttling.
- Keep MySQL on the same machine or a private network, with verified TLS for connections across hosts. Set `BB_DB_SSL_CA` to the trusted CA file and use a `BB_DB_HOST` that matches the database certificate. The app enables HSTS on its own hostname. Enable subdomain coverage and browser preloading only after confirming that all affected hosts support HTTPS. Configure database backups, test a restore into a separate database, and schedule `python manage.py prune_auth` daily to clear expired sessions and old rate-limit records.

```bash
python manage.py check --deploy
gunicorn --bind 127.0.0.1:8000 --workers 2 backend.wsgi:application
```
