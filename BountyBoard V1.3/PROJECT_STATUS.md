# Bounty Board — Current Development Status

## Working in this build

- C++17 backend and SQLite database
- Host/Client authentication
- Editable account folders with automatic re-sync
- Editable task folders with automatic re-sync
- Small-job task board and category filters
- Host task posting
- Client task requests
- Host applicant accept/reject
- Assigned/completed task tracking
- Ratings/reviews
- Activity page
- Top-right Activity Peek showing recent application/task activity

## Current task categories

- Yard Work
- Pet Care
- Childcare
- Errands & Moving
- Misc

The previous Cleaning category has been removed.

## Editable development data

Accounts:
`database/accounts/<username>/account.ini`

Tasks:
`database/tasks/<task>/task.ini`

Edits are synchronized into SQLite on the next website/API refresh.
