#!/usr/bin/env bash
set -euo pipefail

# Create the private OTA CA (once) and an HTTPS certificate for the OTA server.
#   run ota setup 192.168.1.106 [more IPs or DNS names]
# Output in host/data/ota (or $OTA_DIR): tls/ca.crt is what the firmware embeds
# (OTA_CA_CERT); tls/ca.key never leaves this machine. Rerun to reissue the
# server certificate, e.g. for a new address: the CA, and so the firmware, stay valid.

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
dir="${OTA_DIR:-$ROOT_DIR/host/data/ota}"
if (( $# == 0 )); then
    echo "Usage: run ota setup <server-ip-or-name> [more...]" >&2
    exit 1
fi

san=""
for name in "$@"; do
    if [[ "$name" =~ ^[0-9]+\.[0-9]+\.[0-9]+\.[0-9]+$ ]]; then san+="${san:+,}IP:$name"; else san+="${san:+,}DNS:$name"; fi
done

mkdir -p "$dir/tls" "$dir/www/sentinel"
chmod 700 "$dir/tls"
cd "$dir/tls"
umask 077

if [[ ! -f ca.key ]]; then
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes -days 3650 \
        -keyout ca.key -out ca.crt -subj "/CN=iotpp OTA CA" \
        -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" 2>/dev/null
    echo "Created CA: $dir/tls/ca.crt"
fi

openssl req -newkey ec -pkeyopt ec_paramgen_curve:P-256 -nodes \
    -keyout server.key.tmp -out server.csr -subj "/CN=$1" 2>/dev/null
openssl x509 -req -in server.csr -CA ca.crt -CAkey ca.key -CAcreateserial -days 3650 -out server.crt.tmp \
    -extfile <(printf 'subjectAltName=%s\nbasicConstraints=critical,CA:FALSE\nkeyUsage=critical,digitalSignature\nextendedKeyUsage=serverAuth\n' "$san") 2>/dev/null
mv server.key.tmp server.key
mv server.crt.tmp server.crt
rm -f server.csr
chmod 644 ca.crt server.crt
openssl verify -CAfile ca.crt server.crt
echo "Server certificate for $san: $dir/tls/server.crt"
