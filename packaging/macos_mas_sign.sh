#!/usr/bin/env bash
# Mac App Store 서명과 pkg (#360). 사용법:
#   macos_mas_sign.sh <OnPdf.app> <앱 서명 identity> <설치기 서명 identity> <팀 ID> <프로비저닝 프로파일> <출력 .pkg>
# 순서: 프로파일 넣기 → 안쪽(dylib·플러그인·프레임워크)부터 Apple Distribution 서명(하드닝 런타임)
#       → 앱 본체를 App Store 권한(packaging/macos/onpdf-mas.entitlements)으로 → 검증 → productbuild pkg
set -euo pipefail
app="$1"
app_identity="$2"
installer_identity="$3"
team="$4"
profile="$5"
pkg="$6"
root="$(cd "$(dirname "$0")/.." && pwd)"

cp "$profile" "$app/Contents/embedded.provisionprofile"
ent="$(mktemp -t onpdf-mas).entitlements"
sed "s/@TEAM_ID@/$team/g" "$root/packaging/macos/onpdf-mas.entitlements" > "$ent"
plutil -lint "$ent"

sign() { codesign --force --timestamp --options runtime -s "$app_identity" "$@"; }
# 낱 dylib (프레임워크 밖) → 프레임워크 묶음 → 앱
while IFS= read -r -d '' f; do sign "$f"; done < <(find "$app/Contents" -name '*.dylib' -type f -not -path '*.framework/*' -print0)
while IFS= read -r -d '' f; do sign "$f"; done < <(find "$app/Contents" -name '*.framework' -type d -prune -print0)
sign --entitlements "$ent" "$app"

codesign --verify --deep --strict --verbose=2 "$app"
codesign -d --entitlements - "$app" | grep -q "com.apple.security.app-sandbox" || {
  echo "::error::app sandbox entitlement missing"; exit 1; }

productbuild --component "$app" /Applications --sign "$installer_identity" "$pkg"
pkgutil --check-signature "$pkg"
ls -l "$pkg"
