#!/usr/bin/env powershell
param (
  [string]$BuildRoot,
  [string]$SourceRoot = (Join-Path $PSScriptRoot '..'),
  [string]$Mode
)

$SourceRoot = (Resolve-Path -LiteralPath $SourceRoot).Path
if (!$BuildRoot -or $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildRoot) -eq $SourceRoot) {
  $BuildRoot = Join-Path $SourceRoot 'build'
}
python (Join-Path $PSScriptRoot 'version.py') $BuildRoot $SourceRoot $Mode
exit $LASTEXITCODE
