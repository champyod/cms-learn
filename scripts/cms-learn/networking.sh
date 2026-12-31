#!/usr/bin/env bash
# Reverse-proxy selection, runtime Caddyfile generation and endpoint helpers.

proxy_mode() {
  local value=""
  [ -f "$RUNTIME_DIR/proxy-mode" ] && value="$(cat "$RUNTIME_DIR/proxy-mode")"
  case "$value" in
    standalone|reverse-proxy|custom) printf '%s\n' "$value" ;;
    *) printf 'standalone\n' ;;
  esac
}

exposure_mode() {
  local value=""
  [ -f "$RUNTIME_DIR/exposure" ] && value="$(cat "$RUNTIME_DIR/exposure")"
  case "$value" in
    private|public) printf '%s\n' "$value" ;;
    *) printf 'private\n' ;;
  esac
}

proxy_http_port() { env_value CMS_PROXY_HTTP_PUBLISH; }
proxy_https_port() { env_value CMS_PROXY_HTTPS_PUBLISH; }
proxy_local_port() { env_value CMS_PROXY_LOCAL_PUBLISH; }

valid_cidr() {
  local cidr="$1" address prefix octet
  case "$cidr" in
    */*) address="${cidr%/*}"; prefix="${cidr##*/}" ;;
    *) return 1 ;;
  esac
  case "$prefix" in ''|*[!0-9]*) return 1 ;; esac
  case "$address" in
    *:*)
      [ "$prefix" -ge 0 ] && [ "$prefix" -le 128 ] || return 1
      [[ "$address" =~ ^[0-9A-Fa-f:]+$ ]] || return 1
      ;;
    *)
      [ "$prefix" -ge 0 ] && [ "$prefix" -le 32 ] || return 1
      [[ "$address" =~ ^([0-9]{1,3}\.){3}[0-9]{1,3}$ ]] || return 1
      local IFS=.
      for octet in $address; do
        [ "$octet" -ge 0 ] && [ "$octet" -le 255 ] || return 1
      done
      ;;
  esac
}

upstream_trusted_proxies() {
  local value="${UPSTREAM_TRUSTED_PROXIES:-}"
  [ -n "$value" ] || value="$(env_value UPSTREAM_TRUSTED_PROXIES)"
  printf '%s' "$value"
}

normalize_trusted_proxies() {
  local raw token normalized=""
  raw="$(upstream_trusted_proxies)"
  [ -n "$raw" ] || return 0
  for token in ${raw//,/ }; do
    valid_cidr "$token" || die "UPSTREAM_TRUSTED_PROXIES must contain CIDR ranges: $token"
    normalized="${normalized:+$normalized }$token"
  done
  printf '%s' "$normalized"
}

render_caddyfile() {
  local mode exposure base injection trusted
  mode="$(proxy_mode)"
  exposure="$(exposure_mode)"
  base="${DEPLOY_DIR}/Caddyfile"
  [ -f "$base" ] || die "deploy/Caddyfile is missing"
  trusted="$(normalize_trusted_proxies)"
  injection=''
  if [ "$exposure" = "private" ]; then
    injection=$'\t@private_maintenance {\n\t\tnot path /admin* /auth/* /static/* /healthz /csp-report\n\t}\n\thandle @private_maintenance {\n\t\theader Retry-After 300\n\t\trespond "cms-learn is in private mode" 503\n\t}\n'
  fi
  ensure_runtime_dir
  awk -v mode="$mode" -v injection="$injection" -v trusted="$trusted" '
    function emit_injection() { if (injection != "" && !injected) { printf "%s", injection; injected = 1 } }
    BEGIN { in_crowdsec = 0; in_rate_limit = 0; global_seen = 0 }
    mode == "reverse-proxy" && $0 == "{$DOMAIN} {" {
      print "http://{$DOMAIN} {"; next
    }
    !global_seen && $0 == "{" {
      print; global_seen = 1
      if (trusted != "") {
        print "\tservers {"
        print "\t\ttrusted_proxies static " trusted
        print "\t}"
      }
      next
    }
    mode == "reverse-proxy" && $0 == "\torder crowdsec first" { next }
    mode == "reverse-proxy" && $0 == "\torder appsec after crowdsec" { next }
    mode == "reverse-proxy" && $0 == "\torder rate_limit before basicauth" { next }
    mode == "reverse-proxy" && $0 == "\tcrowdsec {" { in_crowdsec = 1; next }
    mode == "reverse-proxy" && in_crowdsec {
      if ($0 == "\t}") in_crowdsec = 0
      next
    }
    mode == "reverse-proxy" && $0 ~ /^\trate_limit @[A-Za-z0-9_]+ \{$/ { in_rate_limit = 1; next }
    mode == "reverse-proxy" && in_rate_limit {
      if ($0 == "\t}") in_rate_limit = 0
      next
    }
    mode == "reverse-proxy" {
      trimmed = $0
      sub(/^[ \t]+/, "", trimmed)
      sub(/[ \t]+$/, "", trimmed)
      if (trimmed ~ /^#/) next
      if (trimmed == "crowdsec" || trimmed == "appsec") next
    }
    mode == "reverse-proxy" && trimmed == "reverse_proxy gateway:8080 {" {
      print
      print "\t\t\theader_up X-Forwarded-Proto {http.request.header.X-Forwarded-Proto}"
      next
    }
    trusted != "" && mode != "reverse-proxy" && $0 ~ /header_up X-Forwarded-For \{remote_host\}/ {
      sub(/\{remote_host\}/, "{client_ip}")
    }
    trusted != "" && mode != "reverse-proxy" && $0 ~ /header_up X-Real-IP \{remote_host\}/ {
      sub(/\{remote_host\}/, "{client_ip}")
    }
    trusted != "" && mode != "reverse-proxy" && $0 ~ /key \{remote_host\}/ {
      sub(/\{remote_host\}/, "{client_ip}")
    }
    mode == "reverse-proxy" && $0 ~ /header_up X-Forwarded-For \{remote_host\}/ {
      sub(/\{remote_host\}/, "{http.request.header.X-Forwarded-For}")
    }
    mode == "reverse-proxy" && $0 ~ /header_up X-Real-IP \{remote_host\}/ {
      sub(/\{remote_host\}/, "{http.request.header.X-Real-IP}")
    }
    $0 == "\thandle {" { emit_injection() }
    { print }
    END { if (!injected) emit_injection() }
  ' "$base" > "$RUNTIME_DIR/Caddyfile.tmp"
  chmod 0644 "$RUNTIME_DIR/Caddyfile.tmp"
  mv -f "$RUNTIME_DIR/Caddyfile.tmp" "$RUNTIME_DIR/Caddyfile"
}

render_compose_overlay() {
  local mode http_port https_port local_port ports gateway_trusted temp
  mode="$(proxy_mode)"
  http_port="$(proxy_http_port)"
  https_port="$(proxy_https_port)"
  local_port="$(proxy_local_port)"
  temp="$RUNTIME_DIR/compose.yml.tmp"
  ensure_runtime_dir
  {
    printf 'services:\n'
    printf '  proxy:\n'
    printf '    volumes:\n'
    printf '      - ./.runtime/Caddyfile:/etc/caddy/Caddyfile:ro\n'
    case "$mode" in
      reverse-proxy)
        printf '    ports: !override\n'
        printf '      - "127.0.0.1:%s:8080"\n' "$local_port"
        ;;
      custom)
        printf '    ports: !override\n'
        printf '      - "%s:8080"\n' "$http_port"
        printf '      - "%s:8443"\n' "$https_port"
        printf '      - "%s:8443/udp"\n' "$https_port"
        ;;
    esac
    gateway_trusted="$(env_value CMS_GATEWAY_TRUSTED_PROXIES)"
    : "${gateway_trusted:=192.0.2.10/32}"
    printf '  gateway:\n'
    printf '    environment:\n'
    printf '      CMS_GATEWAY_TRUSTED_PROXIES: "%s"\n' "$gateway_trusted"
  } > "$temp"
  chmod 0644 "$temp"
  mv -f "$temp" "$RUNTIME_DIR/compose.yml"
}

write_runtime_config() {
  render_caddyfile
  render_compose_overlay
}

reload_proxy() {
  stack_is_up || return 0
  compose exec -T proxy caddy reload --config /etc/caddy/Caddyfile --adapter caddyfile >/dev/null
}

public_endpoint() {
  local domain mode https_port
  domain="$(env_value DOMAIN)"
  [ -n "$domain" ] || return 0
  mode="$(proxy_mode)"
  https_port="$(proxy_https_port)"
  if [ "$mode" = "custom" ] && [ -n "$https_port" ] && [ "$https_port" != "443" ]; then
    printf 'https://%s:%s\n' "$domain" "$https_port"
  else
    printf 'https://%s\n' "$domain"
  fi
}

print_reverse_proxy_snippet() {
  local domain port
  domain="$(env_value DOMAIN)"
  port="$(proxy_local_port)"
  printf '\nReverse-proxy header contract for %s -> 127.0.0.1:%s:\n' "$domain" "$port"
  printf '  Host: %s\n' "$domain"
  printf '  X-Forwarded-For: client address\n'
  printf '  X-Forwarded-Proto: https\n'
  printf '  X-Accel-Buffering: no\n'
  printf '  proxy_buffering off\n'
}

print_mode_summary() {
  local mode exposure
  mode="$(proxy_mode)"
  exposure="$(exposure_mode)"
  printf 'Proxy mode: %s\n' "$mode"
  printf 'Exposure: %s\n' "$exposure"
  case "$mode" in
    reverse-proxy) printf 'Local bind: 127.0.0.1:%s\n' "$(proxy_local_port)" ;;
    custom) printf 'HTTP port: %s\nHTTPS port: %s\n' "$(proxy_http_port)" "$(proxy_https_port)" ;;
  esac
  printf 'Endpoint: %s\n' "$(public_endpoint)"
}
