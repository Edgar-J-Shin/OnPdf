#!/usr/bin/env bash
# 샌드박스 통합 점검 실행 (#360). 사용법:
#   tests/sandbox/run_sandbox_check.sh <onpdf_sandbox_check.app> <작업 폴더> [서명 identity] [앱 그룹]
# identity 를 비우면 ad-hoc("-"). 앱 그룹(예: TEAMID.op)을 주면 Info.plist OnPdfAppGroup 과 권한에
# 넣는다. 작업 폴더(컨테이너 밖)에 testdata/simple.pdf 사본을 두고, 문서와 함께 한 번·문서 없이 한 번
# 띄운다. 컨테이너의 sandbox_check.log 를 출력하고 필수 항목이 실패하면 1
set -euo pipefail
app="$(cd "$1" && pwd)"
work="$2"
identity="${3:--}"
group="${4:-}"
root="$(cd "$(dirname "$0")/../.." && pwd)"
bundle_id=$(plutil -extract CFBundleIdentifier raw "$app/Contents/Info.plist")
container="$HOME/Library/Containers/$bundle_id/Data"
ent="$(mktemp -t onpdf-sandbox-ent).plist"
if [[ -n "$group" ]]; then
  plutil -replace OnPdfAppGroup -string "$group" "$app/Contents/Info.plist"
  sed "s/@APP_GROUP@/$group/" "$root/packaging/macos/onpdf-sandbox-check.entitlements" > "$ent"
else
  plutil -remove OnPdfAppGroup "$app/Contents/Info.plist" 2>/dev/null || true
  python3 - "$root/packaging/macos/onpdf-sandbox-check.entitlements" "$ent" <<'PY'
import plistlib, sys
d = plistlib.load(open(sys.argv[1], 'rb'))
d.pop('com.apple.security.application-groups', None)
plistlib.dump(d, open(sys.argv[2], 'wb'))
PY
fi
codesign --force --sign "$identity" --entitlements "$ent" "$app"
codesign -d --entitlements - "$app" >/dev/null
/System/Library/Frameworks/CoreServices.framework/Frameworks/LaunchServices.framework/Support/lsregister -f "$app"

mkdir -p "$work"
doc="$work/한글 점검.pdf"
cp "$root/testdata/simple.pdf" "$doc"
rm -f "$container/sandbox_check.log" "$container/bookmark.bin"
log="$container/sandbox_check.log"
# 띄우고 "== done" 줄이 n 개가 될 때까지 기다린다 (90초 — 확인 창 등으로 멈추면 죽이고 실패)
run_once() {
  local want="$1"; shift
  open -n -a "$app" "$@"
  for _ in $(seq 180); do
    [[ -f "$log" && $(grep -c "^== done" "$log") -ge "$want" ]] && break
    sleep 0.5
  done
  sleep 1
  pkill -f "$app/Contents/MacOS/" 2>/dev/null || true
}
run_once 1 "$doc"
run_once 2
[[ -f "$log" ]] || { echo "::error::no log at $log (was the app sandboxed and launched?)"; exit 1; }
cat "$log"
grep -q "^== done required-failures=0$" <(grep "^== done" "$log" | tail -1) || {
  echo "::error::sandbox check failed"; exit 1; }
# 두 번 모두 끝났는지 (문서 한 번 + 다시 열기 한 번)
[[ $(grep -c "^== done" "$log") -ge 2 ]] || { echo "::error::relaunch did not run"; exit 1; }
grep -q "^FAIL" "$log" && { echo "::error::required check failed"; exit 1; }
echo "sandbox check passed"
