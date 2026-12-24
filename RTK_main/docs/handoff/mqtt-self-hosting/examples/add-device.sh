#!/usr/bin/env bash
# Register a device, or replace its password: username = SN, random password.
# Usage: ./add-device.sh <SN>
set -euo pipefail
cd "$(dirname "$0")"
sn="${1:-}"
if [[ ! "$sn" =~ ^[A-Za-z0-9_-]{1,63}$ || "$sn" == "backend" || "$sn" == "me" ]]; then
  echo "usage: ./add-device.sh <SN>" >&2
  exit 2
fi
# Accounts with their own "user" section in the ACL are backends, never devices.
if grep -qxF "user $sn" broker/acl; then
  echo "'$sn' is reserved in broker/acl" >&2
  exit 2
fi
# 15 characters: the longest password the mobile app can enter.
password="$(openssl rand -hex 8)"
password="${password:0:15}"
./set-password.sh "$sn" <<< "$password"
# The broker re-reads the password file on SIGHUP. Not running yet is fine.
docker compose kill -s HUP broker > /dev/null 2>&1 || true
echo "Username: $sn"
echo "Password: $password"
