param([string]$Target = "api/templates")

$repo = Split-Path -Parent $PSScriptRoot
bun run (Join-Path $repo "tools/port-templates.ts") --check $Target

if ($LASTEXITCODE -eq 0) {
  Write-Output "templates gate: OK"
  exit 0
}

Write-Error "templates gate FAILED: api/templates does not match the design package"
Write-Error "  run: bun run tools/port-templates.ts"
exit 1
