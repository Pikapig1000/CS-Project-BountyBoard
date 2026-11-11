#!/usr/bin/env bash
# Run against a local instance after seed_demo.
set -euo pipefail
base="${BASE_URL:-http://localhost:5000}"
tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

curl -fsS "$base/api/health" | grep -q 'working'
curl -fsS "$base/api/tasks" | grep -q '"tasks"'

for role in host client; do
    jar="$tmp/$role.cookies"
    curl -fsS -c "$jar" "$base/api/me" > /dev/null
    csrf="$(awk '$6 == "csrftoken" {print $7}' "$jar")"
    curl -fsS -b "$jar" -c "$jar" -H "X-CSRFToken: $csrf" \
        --data-urlencode "username=${role}demo" --data-urlencode 'password=Password123!' \
        "$base/api/login" | grep -q '"ok": true'
    curl -fsS -b "$jar" "$base/api/activity" | grep -q '"counts"'
done
echo 'PASS: API smoke test'
