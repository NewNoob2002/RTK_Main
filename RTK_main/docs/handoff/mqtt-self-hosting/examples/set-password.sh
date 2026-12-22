#!/usr/bin/env bash
# Set one broker account password, read from standard input.
# Usage: ./set-password.sh <username> <<< "$password"
set -euo pipefail
cd "$(dirname "$0")"
read -r password
printf '%s\n%s\n' "$password" "$password" | docker run --rm -i -u "$(id -u):$(id -g)" \
  -v "$PWD/secrets/broker:/mosquitto/secrets" --entrypoint mosquitto_passwd \
  eclipse-mosquitto:2.1.4-alpine /mosquitto/secrets/passwd "$1" > /dev/null
