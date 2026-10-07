#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DB_PATH="$ROOT_DIR/data/bountyboard.db"

rm -f "$DB_PATH" "$DB_PATH-shm" "$DB_PATH-wal"

echo "Development database removed."
echo "Your next server start will rebuild it from:"
echo "  database/seed/accounts.json"
echo "  database/seed/tasks.json"
echo "  database/seed/reviews.json"
echo
echo "Start the server with:"
echo "  ./build/bounty_board_server"
