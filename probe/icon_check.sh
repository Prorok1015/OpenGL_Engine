#!/usr/bin/env bash
set -euo pipefail
packaged="$1"
version="$(powershell -NoProfile -Command "(Get-Item '$(cygpath -w "${packaged}/Empty Project.exe")').VersionInfo.FileVersion" | tr -d '\r')"
if [[ "$version" != "1.2.3.0" ]]; then echo "::error::the packaged exe says version '${version}', not 1.2.3.0"; exit 1; fi
pixel="$(powershell -NoProfile -Command "Add-Type -AssemblyName System.Drawing; [System.Drawing.Icon]::ExtractAssociatedIcon('$(cygpath -w "${packaged}/Empty Project.exe")').ToBitmap().GetPixel(16, 16).Name" | tr -d '\r')"
if [[ "$pixel" != "ffe01020" ]]; then echo "::error::the packaged exe does not show the project's icon (its pixel is '${pixel}')"; exit 1; fi
echo "icon and version: ok"
