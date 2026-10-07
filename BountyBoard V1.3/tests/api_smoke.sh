#!/usr/bin/env bash
set -euo pipefail

BASE_URL="${BASE_URL:-http://localhost:5000}"
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

echo "1/6 Health check"
curl -fsS "$BASE_URL/api/health" >/dev/null

echo "2/6 Open tasks"
curl -fsS "$BASE_URL/api/tasks" | grep -q '"tasks"'

echo "3/6 Host login"
curl -fsS -c "$TMP_DIR/host.cookies" \
  -X POST -H 'Content-Type: application/x-www-form-urlencoded' \
  --data 'username=hostdemo&password=Password123%21' \
  "$BASE_URL/api/login" | grep -q '"role":"host"'

echo "4/6 Host activity"
curl -fsS -b "$TMP_DIR/host.cookies" "$BASE_URL/api/my/tasks" | grep -q '"tasks"'

echo "5/6 Client login"
curl -fsS -c "$TMP_DIR/client.cookies" \
  -X POST -H 'Content-Type: application/x-www-form-urlencoded' \
  --data 'username=clientdemo&password=Password123%21' \
  "$BASE_URL/api/login" | grep -q '"role":"client"'

echo "6/6 Client activity"
curl -fsS -b "$TMP_DIR/client.cookies" "$BASE_URL/api/my/applications" | grep -q '"applications"'

echo "PASS: Bounty Board API smoke test completed successfully."
