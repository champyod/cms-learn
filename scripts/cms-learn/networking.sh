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

render_caddyfile() {
  local mode exposure base source transform injection
  mode="$(proxy_mode)"
  exposure="$(exposure_mode)"
  base="${DEPLOY_DIR}/Caddyfile"
  [ -f "$base" ] || die "deploy/Caddyfile is missing"
  injection=''
  if [ "$exposure" = "private" ]; then
    injection=$'\t@private_maintenance {\n\t\tnot path /admin* /auth/* /static/* /healthz /csp-report\n\t}\n\thandle @private_maintenance {\n\t\theader Retry-After 300\n\t\trespond "cms-learn is in private mode" 503\n\t}\n'
  fi
  ensure_runtime_dir
  awk -v mode="$mode" -v injection="$injection" '
    function emit_injection() { if (injection != "" && !injected) { printf "%s", injection; injected = 1 } }
    mode == "reverse-proxy" && $0 == "{$DOMAIN} {" {
      print "http://{$DOMAIN} {"; next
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
  printf '\nReverse-proxy snippets for %s -> 127.0.0.1:%s\n' "$domain" "$port"
  printf '\nNginx:\n'
  printf 'server {\n'
  printf '  listen 80;\n'
  printf '  listen 443 ssl http2;\n'
  printf '  server_name %s;\n' "$domain"
  printf '  # ssl_certificate /etc/letsencrypt/live/%s/fullchain.pem;\n' "$domain"
  printf '  # ssl_certificate_key /etc/letsencrypt/live/%s/privkey.pem;\n' "$domain"
  printf '  location / {\n'
  printf '    proxy_pass http://127.0.0.1:%s;\n' "$port"
  printf '    proxy_http_version 1.1;\n'
  printf '    proxy_set_header Host $host;\n'
  printf '    proxy_set_header X-Forwarded-Proto https;\n'
  printf '    proxy_set_header X-Forwarded-For $proxy_add_x_forwarded_for;\n'
  printf '  }\n'
  printf '}\n'
  printf '\nCaddy:\n'
  printf '%s {\n' "$domain"
  printf '  reverse_proxy 127.0.0.1:%s {\n' "$port"
  printf '    header_up X-Forwarded-For {remote_host}\n'
  printf '  }\n'
  printf '}\n'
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
