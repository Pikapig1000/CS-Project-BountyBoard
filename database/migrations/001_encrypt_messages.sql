-- Populated by the startup migration before atomically replacing the plaintext table.
CREATE TABLE messages_encrypted_migration (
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
