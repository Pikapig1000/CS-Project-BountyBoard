# Bounty Board — Activity + Editable Account Folders

This version focuses on small everyday jobs and adds:

- C++17 backend
- SQLite database
- Host and Client accounts
- Task posting, browsing, searching, filtering, and sorting
- Task applications and Host accept/reject
- Two-sided task completion
- Ratings/reviews
- **Activity Peek** in the top-right hero card, matching the earlier site layout
- Full Activity page for applications, accepted quests, and tasks
- **Editable account folders that re-sync on the next browser refresh**
- Editable task folders that also re-sync on refresh
- Categories: Yard Work, Pet Care, Childcare, Errands & Moving, Misc

## Important: editable accounts are now authoritative

Each account has its own folder:

```text
database/
└── accounts/
    ├── hostdemo/
    │   └── account.ini
    ├── noah/
    │   └── account.ini
    ├── maya/
    │   └── account.ini
    └── clientdemo/
        └── account.ini
```

For example:

```ini
username=noah
display_name=Noah
password=Password123!
role=host
bio=Mostly looking for help with yard work and pet care.
enabled=true
```

Edit `display_name`, `password`, `role`, `bio`, or `enabled`, save the file, and refresh the website. The page also re-syncs when the browser regains focus and periodically while open.

The C++ backend re-reads the account folders on API requests and updates SQLite automatically. You no longer have to delete the database just to make a display-name or password edit take effect.

**Password note:** these editable files are development/demo files, so they contain plaintext demo passwords. Do not put real passwords in them or use this scheme for a production website. SQLite stores a derived password hash, not the plaintext value.

Changing a password takes effect on the next login. An already logged-in browser session stays logged in until logout/server restart.

## Editable tasks

Tasks also live in individual folders:

```text
database/
└── tasks/
    ├── mow-lawn/
    │   └── task.ini
    ├── dog-sit/
    │   └── task.ini
    └── ...
```

Edit a task file and refresh the website. Tasks posted through the website also create their own folder here.

## Requirements — WSL Ubuntu

Install:

```bash
sudo apt update
sudo apt install -y build-essential cmake git libsqlite3-dev libssl-dev curl
```

## Build from scratch

From the project root:

```bash
rm -rf build
cmake -S . -B build
cmake --build build
```

Run:

```bash
./build/bounty_board_server
```

Open:

```text
http://localhost:5000
```

Stop:

```text
Ctrl+C
```

If you see `Text file busy`:

```bash
pkill -f bounty_board_server
cmake --build build
./build/bounty_board_server
```

## Demo accounts

Host accounts:

```text
hostdemo / Password123!
noah     / Password123!
maya     / Password123!
```

Client:

```text
clientdemo / Password123!
```

## Normal workflow

### Editing only account/task files

You do **not** need to rebuild.

1. Edit an `account.ini` or `task.ini`
2. Save
3. Refresh `http://localhost:5000`

### Editing C++ code

```bash
cmake --build build
./build/bounty_board_server
```

### Editing HTML/CSS/JavaScript

Save the file and refresh the browser.

## Resetting runtime data

If you want to wipe applications and reviews, and other SQLite runtime state while keeping your editable account/task folders:

```bash
./scripts/reset_database.sh
./build/bounty_board_server
```

The account/task folders will be re-imported automatically.

## Category list

The task categories are now:

- Yard Work
- Pet Care
- Childcare
- Errands & Moving
- Misc

The old Cleaning category has been removed.


## Seamless UI fixes

This version returns the frontend to the earlier cream/green Bounty Board style and fixes the intermittent JavaScript error:

```text
Cannot read properties of null (reading 'reset')
```

The submit handlers now retain the form reference before any asynchronous API work. Posting a task, signing in, registering, and submitting a review now reset/close their forms safely and refresh the relevant data automatically.

The UI also re-fetches account/task/activity data after actions, so you should not need to manually refresh just to see your own change.

## Messaging

This version intentionally does not include an in-app messaging system. Activity is limited to applications, assignments, completion, and reviews.
