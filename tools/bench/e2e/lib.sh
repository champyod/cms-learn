#!/usr/bin/env bash
# Shared helpers for the live E2E drivers: compose image lookup, pinned-image availability, ephemeral
# container naming and the blocked/fail conventions (0 pass, 1 failed, 77 BLOCKED).
set -uo pipefail

e2e_compose_image() {  # root, compose service name -> pinned image reference
  local root="$1" service="$2"
  bun -e 'const y = Bun.YAML.parse(await Bun.file(process.argv[1]).text()); const image = y?.services?.[process.argv[2]]?.image; if (!image) process.exit(1); console.log(image);' \
    "$root/deploy/docker-compose.yml" "$service"
}

e2e_have_docker() {
  command -v docker >/dev/null 2>&1 && docker info >/dev/null 2>&1
}

e2e_image_ready() {  # image -> 0 when present locally or pulled (CMS_E2E_ALLOW_PULL=1)
  local image="$1"
  if docker image inspect "$image" >/dev/null 2>&1; then
    return 0
  fi
  if [ "${CMS_E2E_ALLOW_PULL:-0}" = "1" ]; then
    docker pull -q "$image" >/dev/null 2>&1 && return 0
  fi
  return 1
}

e2e_blocked() {  # piece, prerequisite
  printf 'BLOCKED  %s - %s\n' "$1" "$2"
  exit 77
}

e2e_published_port() {  # container, internal port -> host loopback port
  local name="$1" port="$2"
  docker port "$name" "${port}/tcp" 2>/dev/null | head -1 | sed 's/.*://'
}

e2e_wait_tcp() {  # host, port -> 0 once a TCP connect succeeds (bounded)
  local host="$1" port="$2" attempts="${3:-40}"
  for _ in $(seq 1 "$attempts"); do
    if (exec 3<>"/dev/tcp/${host}/${port}") >/dev/null 2>&1; then
      return 0
    fi
    sleep 0.5
  done
  return 1
}

e2e_make_test_pki() {  # dir -> $dir/tls/{ca.crt,ca.key,tls.crt,tls.key,client.crt,client.key}
  local dir="$1/tls"
  mkdir -p "$dir" && chmod 755 "$dir" || return 1
  openssl ecparam -name prime256v1 -genkey -noout -out "$dir/ca.key" 2>/dev/null || return 1
  openssl req -x509 -new -key "$dir/ca.key" -days 1 -subj "/CN=cms-e2e-test-ca" \
    -addext "basicConstraints=critical,CA:TRUE" -addext "keyUsage=critical,keyCertSign,cRLSign" \
    -out "$dir/ca.crt" 2>/dev/null || return 1
  openssl ecparam -name prime256v1 -genkey -noout -out "$dir/tls.key" 2>/dev/null || return 1
  openssl req -new -key "$dir/tls.key" -subj "/CN=localhost" -out "$dir/server.csr" 2>/dev/null || return 1
  openssl x509 -req -in "$dir/server.csr" -CA "$dir/ca.crt" -CAkey "$dir/ca.key" -CAcreateserial -days 1 \
    -extfile <(printf 'subjectAltName=DNS:localhost,IP:127.0.0.1\nextendedKeyUsage=serverAuth\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature\n') \
    -out "$dir/tls.crt" 2>/dev/null || return 1
  openssl ecparam -name prime256v1 -genkey -noout -out "$dir/client.key" 2>/dev/null || return 1
  openssl req -new -key "$dir/client.key" -subj "/CN=cms-e2e-client" -out "$dir/client.csr" 2>/dev/null || return 1
  openssl x509 -req -in "$dir/client.csr" -CA "$dir/ca.crt" -CAkey "$dir/ca.key" -CAcreateserial -days 1 \
    -extfile <(printf 'subjectAltName=DNS:cms-e2e-client\nextendedKeyUsage=clientAuth\nbasicConstraints=CA:FALSE\nkeyUsage=digitalSignature\n') \
    -out "$dir/client.crt" 2>/dev/null || return 1
  rm -f "$dir/server.csr" "$dir/client.csr" "$dir/ca.srl"
  chmod 644 "$dir"/*.crt "$dir"/*.key
}
