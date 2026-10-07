# Editable Development Seed Data

These files control the accounts, tasks, and reviews that are created the first time a fresh development database starts.

## accounts.json

Edit this file to add/remove starting accounts.

Required fields:
- `username`: 3-30 letters, numbers, `_`, or `-`
- `password`: at least 8 characters
- `displayName`: visible name
- `role`: `host` or `client`

Passwords in this file are only development seed values. The C++ server hashes them before storing them in SQLite.

## tasks.json

Edit this file to add/remove starting tasks.

Important fields:
- `seedKey`: unique human-readable key used by `reviews.json`
- `hostUsername`: must match a username in `accounts.json`
- `title`, `description`, `category`
- `budget`: whole-number dollar amount
- `paymentMethod`
- `deadline`: recommended `YYYY-MM-DD`
- `status`: `open`, `assigned`, `completed`, or `cancelled`

For an `assigned` or `completed` task, also provide `assignedClientUsername`.
For a completed demo task, you can set `hostCompleted` and `clientCompleted` to `true`.

## reviews.json

Optional starting reviews.

- `taskKey` must match a `seedKey` from `tasks.json`
- `reviewerUsername` and `revieweeUsername` must exist in `accounts.json`
- `rating` must be 1-5

## Apply Your Edits

The seed files are read only when the database is empty/new.

Stop the server, then run from the project root:

```bash
./scripts/reset_database.sh
```

Then start the server again:

```bash
./build/bounty_board_server
```

This recreates `data/bountyboard.db` from the current JSON files.

## Host vs. Client roles

Only accounts whose `role` is `host` can post tasks. Only accounts whose `role` is `client` can apply for tasks.

In the included seed data, `hostdemo`, `noah`, and `maya` are Hosts; `clientdemo` is a Client. If you change a role in `accounts.json`, reset the database before testing so SQLite gets the updated role.
