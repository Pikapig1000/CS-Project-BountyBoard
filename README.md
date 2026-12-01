# BountyboardProjectPrototype

Bounty Board is a C++17 + SQLite web application for posting and completing small everyday jobs. The browser interface is HTML/CSS/JavaScript, `backend/src/main.cpp` serves the site and API, and `data/bountyboard.db` is the single source of truth for accounts, tasks, applications, assignments, completion status, and reviews.

## Main files

- `index.html` — page structure and forms.
- `style.css` — visual styling and responsive layout.
- `app.js` — browser behavior and API calls.
- `backend/src/main.cpp` — C++ HTTP server, authentication, task workflow, security checks, and SQLite access.
- `database/schema.sql` — blueprint for SQLite tables and relationships.
- `data/bountyboard.db` — local application database created on first run, excluded from Git.
- `CMakeLists.txt` — CMake build configuration.

## Demo accounts

- Host: `hostdemo` / `Password123!`
- Client: `clientdemo` / `Password123!`
- Additional Hosts: `noah` / `Password123!`, `maya` / `Password123!`

These are demonstration credentials only.

## Build and run on Windows PowerShell

From the project folder:

```powershell
cmake -S . -B build
cmake --build build
```

Run whichever executable location your CMake generator creates:

```powershell
.\build\bounty_board_server.exe
```

or:

```powershell
.\build\Debug\bounty_board_server.exe
```

Open `http://localhost:5000`.

## Build and run on Ubuntu / WSL

Install dependencies:

```bash
sudo apt update
sudo apt install -y build-essential cmake libsqlite3-dev libssl-dev curl
```

Build and run:

```bash
cmake -S . -B build
cmake --build build
./build/bounty_board_server
```

## Public demo with Cloudflare Quick Tunnel

Keep the Bounty Board server running in one terminal. In a second PowerShell window run:

```powershell
cloudflared tunnel --url http://127.0.0.1:5000 --protocol http2
```

Open the new `https://...trycloudflare.com` address on your phone or another computer. The server now accepts both normal Content-Length requests and proxy-style chunked requests, so `--no-chunked-encoding` is not required.

## Database behavior

SQLite is the only runtime data source. The old editable account/task/review INI synchronization system is not used. On the first run, the backend creates `data/bountyboard.db` from `database/schema.sql` and inserts a small set of demo records if the users table is empty.

Passwords are stored as salted PBKDF2-HMAC-SHA256 hashes. The browser never receives password hashes or exact task coordinates.

## Location behavior

A Host can choose Remote or In-person when posting a task. In-person tasks use a short public location label such as `San Marcos, TX`. The website does not request browser GPS location or calculate user distance.


## Terms and task moderation

New accounts must agree to the current Terms & Conditions before registration can continue. The project does not store a Terms version or acceptance timestamp in the user record.

Task creation is checked by the C++ backend against a deliberately narrow list of explicit prohibited phrases covering clearly illegal or inappropriate requests such as violence-for-hire, sexual services/exploitation, hard-drug sales, fraud/theft, malicious credential theft, and explosives. The list intentionally avoids broad ambiguous words so normal small-job descriptions are not unnecessarily blocked. A future AI moderation layer can add contextual review without replacing the backend safety checks.

## Task messaging

1. Sign in as the host and accept a client's application.
2. In **Activity**, either participant clicks **Message** beside the task.
3. The recipient opens **Message requests** and accepts or declines.
4. After acceptance, use the bottom-right Messages panel to chat or switch task contexts.

Messages have timestamps and are stored in SQLite under a separate `context_id` for each accepted assignment. Sent messages, context snapshots, and consent events are read-only. After both participants complete the task, the correspondence remains available as read-only history.

Messages persist while the other user is offline. The panel checks for updates while open. Drafts survive Activity refreshes and context switches within the page, and clear when signing out. A declined request has a one-minute cooldown. Sending is limited to 4,000 characters per message and 20 messages per user per minute.

New messaging tables are created automatically on startup. Existing assigned/completed tasks receive contexts without changing their task data.

## Message encryption at rest

**No extra setup:** run the server normally. On first use, it generates a private key at `~/.config/bountyboard/message.key` (Windows: `%USERPROFILE%/.config/bountyboard/message.key`). Later launches load that same key automatically. No Python helper or environment variable is required.

Message text is encrypted with **AES-256-GCM** before SQLite receives it. The server checks login and conversation permissions before returning decrypted messages. This is encryption at rest, not end-to-end encryption; other database fields and message metadata remain readable. Use HTTPS for shared demos and production.

**Keep the key.** To move or restore an existing database, also copy its original key to that machine's key location. Missing, incorrect or malformed keys stop startup without replacing the key or overwriting messages. Keys and runtime databases are excluded from Git. Back up the key separately; losing it makes the saved messages unreadable.

Existing plaintext messages migrate automatically before the server accepts traffic, preserving IDs, timestamps and history. Stop other servers using the same database before upgrading. Migration cleans plaintext remnants from the current SQLite database and WAL; old backups, disk snapshots and Git history are not retroactively encrypted. Production disks and backup storage should also be encrypted.

Optional production override: set `BB_MESSAGE_KEY_FILE` to the absolute path of an existing, privately managed key file (64 hexadecimal characters). An explicit override is never generated or replaced automatically. Linux/macOS keys must be owned by the server user with permission `600`. Replacing a key is not key rotation; rotation requires re-encrypting existing messages.

## Messaging tests

With Python 3, CMake, a C++17 compiler, SQLite development files, and OpenSSL development files installed:

```bash
python3 tests/messaging_test.py
```

Tests build the app, seed isolated demo fixtures, and use disposable databases, temporary keys and temporary servers. They cover automatic first-run setup, key reuse and loss protection, encrypted storage, nonce uniqueness, tamper detection, missing/wrong keys, plaintext migration and rollback, backup restoration, and messaging regressions. No project database or real message key is used.
