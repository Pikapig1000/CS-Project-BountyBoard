# BountyboardProjectPrototype

Bounty Board is a C++17 + SQLite web application for posting and completing small everyday jobs. The browser interface is HTML/CSS/JavaScript, `backend/src/main.cpp` serves the site and API, and `data/bountyboard.db` is the single source of truth for accounts, tasks, applications, assignments, completion status, and reviews.

## Main files

- `index.html` — page structure and forms.
- `style.css` — visual styling and responsive layout.
- `app.js` — browser behavior and API calls.
- `backend/src/main.cpp` — C++ HTTP server, authentication, task workflow, security checks, and SQLite access.
- `database/schema.sql` — blueprint for SQLite tables and relationships.
- `data/bountyboard.db` — actual application database created on first run.
- `CMakeLists.txt` — CMake build configuration.

## Demo accounts

- Host: `hostdemo` / `Password123!`
- Client: `clientdemo` / `Password123!`
- Additional Hosts: `noah` / `Password123!`, `maya` / `Password123!`

These are demonstration credentials only.

## Build and run on Windows PowerShell

From the project folder:

```powershell
Remove-Item -Recurse -Force build -ErrorAction SilentlyContinue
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
rm -rf build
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
