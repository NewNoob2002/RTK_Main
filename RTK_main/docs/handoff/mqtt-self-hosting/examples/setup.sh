#!/usr/bin/env bash
# First-time setup: private CA, broker certificate, backend account.
# Usage: ./setup.sh <address devices will connect to: DNS name or IPv4>
set -euo pipefail
cd "$(dirname "$0")"
umask 077

host="${1:-}"
if [[ ! "$host" =~ ^[A-Za-z0-9.-]{1,63}$ ]]; then
  echo "usage: ./setup.sh <dns-name-or-ipv4>   (max 63 characters)" >&2
  exit 2
fi
if [[ -e secrets || -e .env ]]; then
  echo "secrets/ or .env already exists; refusing to overwrite the CA and accounts" >&2
  exit 1
fi

# For a bare IP the device needs both a DNS-type and an IP-type SAN.
san="DNS:$host"
[[ "$host" =~ ^[0-9.]+$ ]] && san="$san,IP:$host"
san="$san,DNS:broker,DNS:localhost"

mkdir -p secrets/broker data/broker data/app
chmod 600 broker/acl
openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
  -subj "/CN=P2 Example MQTT CA" -keyout secrets/ca.key -out secrets/ca.crt \
  -addext "basicConstraints=critical,CA:TRUE" \
  -addext "keyUsage=critical,keyCertSign,cRLSign"
openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
  -subj "/CN=$host" -keyout secrets/broker/server.key -out secrets/server.csr
openssl x509 -req -in secrets/server.csr -CA secrets/ca.crt -CAkey secrets/ca.key \
  -CAcreateserial -days 825 -out secrets/broker/server.crt -extfile <(
    echo "basicConstraints=critical,CA:FALSE"
    echo "keyUsage=critical,digitalSignature"
    echo "extendedKeyUsage=serverAuth"
    echo "subjectAltName=$san"
  )
rm secrets/server.csr

password="$(openssl rand -hex 24)"
cat > .env <<EOF
HOST_UID=$(id -u)
HOST_GID=$(id -g)
MQTT_HOST=broker
MQTT_PORT=8883
MQTT_USERNAME=backend
MQTT_PASSWORD=$password
MQTT_CA_FILE=/secrets/ca.crt
DB_PATH=/data/p2.sqlite3
EOF
: > secrets/broker/passwd
./set-password.sh backend <<< "$password"

openssl verify -CAfile secrets/ca.crt secrets/broker/server.crt
echo "Done. Import secrets/ca.crt into each device; keep secrets/ca.key offline."
