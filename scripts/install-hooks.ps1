# Install the repository's Git hooks.
$root = Split-Path -Parent $PSScriptRoot
git -C $root config core.hooksPath .githooks
Write-Host "core.hooksPath = .githooks"
Write-Host "pre-commit runs: whitespace check, old-name check, single-exe build."
