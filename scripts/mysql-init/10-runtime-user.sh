#!/bin/bash
set -euo pipefail

# The official MySQL entrypoint runs this file during first initialization.
# Generated hex passwords need no SQL quoting transformations.
runtime_password="$(cat /run/db-config/runtime_password)"
if [[ ! "$runtime_password" =~ ^[a-f0-9]{64}$ ]]; then
    echo "Invalid local runtime password." >&2
    exit 1
fi
MYSQL_PWD="$MYSQL_ROOT_PASSWORD" mysql --protocol=socket -uroot <<SQL
CREATE USER 'bountyboard'@'%' IDENTIFIED BY '$runtime_password';
GRANT SELECT, INSERT, UPDATE, DELETE ON bountyboard.* TO 'bountyboard'@'%';
SQL
