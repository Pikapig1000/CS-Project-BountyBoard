-- Defines the SQLite schema used by the Bounty Board prototype.
PRAGMA foreign_keys = ON;

CREATE TABLE IF NOT EXISTS users (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    username TEXT NOT NULL UNIQUE COLLATE NOCASE,
    display_name TEXT NOT NULL,
    password_salt TEXT NOT NULL,
    password_hash TEXT NOT NULL,
    role TEXT NOT NULL CHECK (role IN ('host','client')),
    bio TEXT NOT NULL DEFAULT '',
    enabled INTEGER NOT NULL DEFAULT 1 CHECK (enabled IN (0,1)),
    created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);

CREATE TABLE IF NOT EXISTS tasks (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    host_id INTEGER NOT NULL,
    title TEXT NOT NULL,
    description TEXT NOT NULL,
    category TEXT NOT NULL,
    budget_cents INTEGER NOT NULL CHECK (budget_cents > 0),
    payment_method TEXT NOT NULL,
    deadline TEXT NOT NULL DEFAULT '',
    work_mode TEXT NOT NULL CHECK (work_mode IN ('in_person','remote')),
    location_label TEXT NOT NULL DEFAULT '',
    latitude REAL,
    longitude REAL,
    status TEXT NOT NULL DEFAULT 'open' CHECK (status IN ('open','assigned','completed','cancelled')),
    assigned_client_id INTEGER,
    host_completed INTEGER NOT NULL DEFAULT 0 CHECK (host_completed IN (0,1)),
    client_completed INTEGER NOT NULL DEFAULT 0 CHECK (client_completed IN (0,1)),
    created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    FOREIGN KEY (host_id) REFERENCES users(id),
    FOREIGN KEY (assigned_client_id) REFERENCES users(id)
);

CREATE TABLE IF NOT EXISTS applications (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    task_id INTEGER NOT NULL,
    client_id INTEGER NOT NULL,
    status TEXT NOT NULL DEFAULT 'pending' CHECK (status IN ('pending','accepted','rejected')),
    created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    UNIQUE(task_id, client_id),
    FOREIGN KEY (task_id) REFERENCES tasks(id) ON DELETE CASCADE,
    FOREIGN KEY (client_id) REFERENCES users(id) ON DELETE CASCADE
);

CREATE TABLE IF NOT EXISTS reviews (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    task_id INTEGER NOT NULL,
    reviewer_id INTEGER NOT NULL,
    reviewed_user_id INTEGER NOT NULL,
    rating INTEGER NOT NULL CHECK (rating BETWEEN 1 AND 5),
    comment TEXT NOT NULL DEFAULT '',
    created_at TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    UNIQUE(task_id, reviewer_id),
    FOREIGN KEY (task_id) REFERENCES tasks(id) ON DELETE CASCADE,
    FOREIGN KEY (reviewer_id) REFERENCES users(id) ON DELETE CASCADE,
    FOREIGN KEY (reviewed_user_id) REFERENCES users(id) ON DELETE CASCADE
);

CREATE INDEX IF NOT EXISTS idx_tasks_status ON tasks(status);
CREATE INDEX IF NOT EXISTS idx_tasks_host ON tasks(host_id);
CREATE INDEX IF NOT EXISTS idx_applications_task ON applications(task_id);
CREATE INDEX IF NOT EXISTS idx_applications_client ON applications(client_id);
CREATE INDEX IF NOT EXISTS idx_reviews_reviewed_user ON reviews(reviewed_user_id);

-- One immutable record of the task and participants for each accepted assignment.
CREATE TABLE IF NOT EXISTS message_contexts (
    context_id TEXT PRIMARY KEY,
    assignment_key TEXT NOT NULL UNIQUE,
    task_id INTEGER NOT NULL REFERENCES tasks(id) ON DELETE RESTRICT,
    host_id INTEGER NOT NULL REFERENCES users(id) ON DELETE RESTRICT,
    client_id INTEGER NOT NULL REFERENCES users(id) ON DELETE RESTRICT,
    task_title TEXT NOT NULL,
    task_description TEXT NOT NULL,
    budget_cents INTEGER NOT NULL,
    payment_method TEXT NOT NULL,
    deadline TEXT NOT NULL,
    work_mode TEXT NOT NULL,
    location_label TEXT NOT NULL,
    request_state TEXT NOT NULL DEFAULT 'none'
        CHECK (request_state IN ('none','pending','accepted','declined')),
    requested_by_id INTEGER REFERENCES users(id) ON DELETE RESTRICT,
    requested_at TEXT,
    decided_at TEXT,
    created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ','now')),
    updated_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ','now')),
    closed_at TEXT,
    CHECK (host_id != client_id),
    CHECK (requested_by_id IS NULL OR requested_by_id IN (host_id, client_id))
);

CREATE TABLE IF NOT EXISTS messages (
    message_id INTEGER PRIMARY KEY AUTOINCREMENT,
    context_id TEXT NOT NULL REFERENCES message_contexts(context_id) ON DELETE RESTRICT,
    sender_id INTEGER NOT NULL REFERENCES users(id) ON DELETE RESTRICT,
    client_message_id TEXT NOT NULL,
    body_ciphertext TEXT NOT NULL CHECK (
        length(body_ciphertext) BETWEEN 63 AND 32061 AND substr(body_ciphertext,1,3)='v1:'
    ),
    created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ','now')),
    UNIQUE (context_id, sender_id, client_message_id)
);

CREATE TABLE IF NOT EXISTS message_reads (
    context_id TEXT NOT NULL REFERENCES message_contexts(context_id) ON DELETE RESTRICT,
    user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE RESTRICT,
    last_read_message_id INTEGER NOT NULL DEFAULT 0,
    PRIMARY KEY (context_id, user_id)
);

CREATE TABLE IF NOT EXISTS context_events (
    event_id INTEGER PRIMARY KEY AUTOINCREMENT,
    context_id TEXT NOT NULL REFERENCES message_contexts(context_id) ON DELETE RESTRICT,
    actor_id INTEGER REFERENCES users(id) ON DELETE RESTRICT,
    event_type TEXT NOT NULL CHECK (event_type IN ('created','requested','accepted','declined','closed')),
    created_at TEXT NOT NULL DEFAULT (strftime('%Y-%m-%dT%H:%M:%fZ','now'))
);

CREATE INDEX IF NOT EXISTS idx_message_contexts_host ON message_contexts(host_id, updated_at);
CREATE INDEX IF NOT EXISTS idx_message_contexts_client ON message_contexts(client_id, updated_at);
CREATE INDEX IF NOT EXISTS idx_messages_context ON messages(context_id, message_id);
CREATE INDEX IF NOT EXISTS idx_messages_sender_time ON messages(sender_id, created_at);
CREATE INDEX IF NOT EXISTS idx_context_events_context ON context_events(context_id, event_id);

CREATE TRIGGER IF NOT EXISTS immutable_message_update BEFORE UPDATE ON messages
BEGIN SELECT RAISE(ABORT, 'Sent messages are read-only'); END;
CREATE TRIGGER IF NOT EXISTS immutable_message_delete BEFORE DELETE ON messages
BEGIN SELECT RAISE(ABORT, 'Sent messages are read-only'); END;
CREATE TRIGGER IF NOT EXISTS immutable_context_snapshot
BEFORE UPDATE OF context_id, assignment_key, task_id, host_id, client_id, task_title,
    task_description, budget_cents, payment_method, deadline, work_mode, location_label, created_at
ON message_contexts
BEGIN SELECT RAISE(ABORT, 'Context snapshots are read-only'); END;
CREATE TRIGGER IF NOT EXISTS immutable_context_delete BEFORE DELETE ON message_contexts
BEGIN SELECT RAISE(ABORT, 'Message contexts are retained'); END;
CREATE TRIGGER IF NOT EXISTS immutable_event_update BEFORE UPDATE ON context_events
BEGIN SELECT RAISE(ABORT, 'Context events are read-only'); END;
CREATE TRIGGER IF NOT EXISTS immutable_event_delete BEFORE DELETE ON context_events
BEGIN SELECT RAISE(ABORT, 'Context events are read-only'); END;
CREATE TRIGGER IF NOT EXISTS enforce_message_consent BEFORE INSERT ON messages
WHEN NOT EXISTS (
    SELECT 1 FROM message_contexts c JOIN tasks t ON t.id=c.task_id
    WHERE c.context_id=NEW.context_id AND NEW.sender_id IN (c.host_id,c.client_id)
      AND c.request_state='accepted' AND c.closed_at IS NULL
      AND t.status='assigned' AND t.host_id=c.host_id AND t.assigned_client_id=c.client_id
)
BEGIN SELECT RAISE(ABORT, 'Messaging requires an active assignment and accepted request'); END;

-- Authenticated key check and resumable plaintext-remnant cleanup state.
CREATE TABLE IF NOT EXISTS message_encryption (
    singleton INTEGER PRIMARY KEY CHECK (singleton=1),
    key_check TEXT NOT NULL,
    cleanup_pending INTEGER NOT NULL CHECK (cleanup_pending IN (0,1))
);
