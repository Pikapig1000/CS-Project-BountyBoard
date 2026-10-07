# Bounty Board Architecture

## High-Level Design

```text
Browser
  |
  |  HTTP requests / fetch()
  v
HTML + CSS + JavaScript Frontend
  |
  |  /api/*
  v
C++17 HTTP/API Server
  |
  |  prepared SQL statements
  v
SQLite Database
```

The C++ process performs two jobs during development:
1. It serves the frontend files (`index.html`, `style.css`, and `app.js`).
2. It exposes API endpoints under `/api/`.

Keeping the frontend and API on the same localhost origin avoids CORS configuration during the class project.

## Database Entities

### users
Stores account identity, role, and password-hash information.

### tasks
Stores Host-created tasks, budget, payment preference, deadline, assignment, and completion state.

### applications
Connects Clients to tasks and tracks `pending`, `accepted`, or `rejected` state.

### reviews
Stores a 1-5 rating and written review after a completed task.

### sessions
Stores server-generated authentication session tokens and expiration timestamps.

## Relationships

```text
User (Host) 1 -------- * Task
Task        1 -------- * Application
User (Client) 1 ------ * Application
Task        1 -------- * Review
User        1 -------- * Review (reviewer)
User        1 -------- * Review (reviewee)
```

## Task Lifecycle

```text
OPEN
  |
  | Host accepts one Client
  v
ASSIGNED
  |
  | Host confirms + Client confirms
  v
COMPLETED
  |
  v
RATINGS / REVIEWS
```

An open task may also be cancelled by its Host.

## Authentication

- Registration and login are handled by the C++ backend.
- Passwords are salted and hashed using PBKDF2-HMAC-SHA256 through OpenSSL.
- The server creates a random session token after successful registration/login.
- The browser receives the token in an `HttpOnly` cookie.
- Backend authorization checks the authenticated user and role before protected actions.

This is appropriate for the course prototype. A production deployment would also require HTTPS, CSRF protection, stronger operational security, rate limiting, and additional validation.

## Core API

| Method | Route | Purpose |
| --- | --- | --- |
| GET | `/api/health` | Backend health check |
| GET | `/api/me` | Current session/account |
| POST | `/api/register` | Create an account |
| POST | `/api/login` | Sign in |
| POST | `/api/logout` | Sign out |
| POST | `/api/profile` | Update display name |
| GET | `/api/tasks` | Browse open tasks |
| POST | `/api/tasks` | Host creates a task |
| POST | `/api/tasks/:id/apply` | Client applies |
| GET | `/api/my/tasks` | Host activity |
| GET | `/api/my/applications` | Client activity |
| GET | `/api/tasks/:id/applications` | Host views applicants |
| POST | `/api/applications/:id/decision` | Host accepts/rejects |
| POST | `/api/tasks/:id/cancel` | Host cancels open task |
| POST | `/api/tasks/:id/complete` | Participant confirms completion |
| POST | `/api/tasks/:id/review` | Participant leaves review |
| GET | `/api/users/:id/reviews` | View user review history |


## Development Seed Data

The project keeps the live application state in SQLite, but the initial development/demo data is intentionally human-editable in VS Code:

```text
database/seed/accounts.json
database/seed/tasks.json
database/seed/reviews.json
```

On startup, the C++ server creates the schema and checks whether the `users` table is empty. If it is empty, the server imports the JSON seed data in a transaction. Account passwords are hashed with the same PBKDF2 flow used for normal registrations before being stored in SQLite.

After changing seed files, developers run `./scripts/reset_database.sh` while the server is stopped. The next server start reconstructs `data/bountyboard.db` from the edited seed files. Existing databases are never automatically overwritten by seed changes.
