#!/usr/bin/env python3
"""릴리스 버전 범프 도구 (표준 라이브러리만).

버전이 적히는 기계적 자리 세 곳을 한 번에 바꾼다:
- CMakeLists.txt  project(... VERSION x.y.z ...)
- vcpkg.json      "version-string": "x.y.z"
- CHANGELOG.md    "## [Unreleased]" 아래에 "## [x.y.z] - 날짜" 절 머리 삽입

README.md·CLAUDE.md 의 "현재 단계" 요약 문구는 편집 판단이 필요해 손대지 않는다
(/release 명령이 CHANGELOG 내용으로 채운다). release.yml 은 태그와 CMakeLists
버전이 다르면 실패하므로, --check 로 세 파일의 일관성을 먼저 확인할 수 있다.

사용:
  python3 scripts/bump_version.py 0.20.0 [--date 2026-12-25]
  python3 scripts/bump_version.py --check
"""
import argparse
import datetime
import json
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
CMAKELISTS = ROOT / "CMakeLists.txt"
VCPKG = ROOT / "vcpkg.json"
CHANGELOG = ROOT / "CHANGELOG.md"

VERSION_RE = re.compile(r"^\d+\.\d+\.\d+$")


def read_versions() -> dict[str, str]:
    cmake = re.search(r"^\s*VERSION\s+(\d+\.\d+\.\d+)\s*$", CMAKELISTS.read_text(), re.M)
    vcpkg = json.loads(VCPKG.read_text()).get("version-string", "")
    changelog = re.search(r"^## \[(\d+\.\d+\.\d+)\]", CHANGELOG.read_text(), re.M)
    return {
        "CMakeLists.txt": cmake.group(1) if cmake else "",
        "vcpkg.json": vcpkg,
        "CHANGELOG.md": changelog.group(1) if changelog else "",
    }


def check() -> int:
    versions = read_versions()
    for name, value in versions.items():
        print(f"{name}: {value or '(못 찾음)'}")
    unique = {v for v in versions.values()}
    if len(unique) != 1 or "" in unique:
        print("불일치: 세 파일의 버전이 다르거나 비어 있다", file=sys.stderr)
        return 1
    print("일치")
    return 0


def bump(version: str, date: str) -> int:
    if not VERSION_RE.match(version):
        print(f"버전 형식 오류: {version} (x.y.z)", file=sys.stderr)
        return 1
    old = read_versions()
    if version in old.values():
        print(f"이미 {version} 인 파일이 있다: {old}", file=sys.stderr)
        return 1

    # CMakeLists.txt — project 블록의 VERSION 줄 하나만
    text = CMAKELISTS.read_text()
    text, n = re.subn(
        r"(^\s*VERSION\s+)\d+\.\d+\.\d+(\s*$)", rf"\g<1>{version}\g<2>", text, count=1, flags=re.M
    )
    if n != 1:
        print("CMakeLists.txt 의 VERSION 줄을 찾지 못했다", file=sys.stderr)
        return 1
    CMAKELISTS.write_text(text)

    # vcpkg.json — 들여쓰기·키 순서를 지키려 문자열 치환 (json.dump 재직렬화 금지)
    text = VCPKG.read_text()
    needle = f'"version-string": "{old["vcpkg.json"]}"'
    if needle not in text:
        print("vcpkg.json 의 version-string 을 찾지 못했다", file=sys.stderr)
        return 1
    VCPKG.write_text(text.replace(needle, f'"version-string": "{version}"', 1))

    # CHANGELOG.md — [Unreleased] 바로 아래 새 절 머리
    text = CHANGELOG.read_text()
    marker = "## [Unreleased]"
    if marker not in text:
        print("CHANGELOG.md 의 [Unreleased] 절을 찾지 못했다", file=sys.stderr)
        return 1
    text = text.replace(marker, f"{marker}\n\n## [{version}] - {date}", 1)
    CHANGELOG.write_text(text)

    print(f"{old['CMakeLists.txt']} → {version} (CMakeLists.txt, vcpkg.json, CHANGELOG.md)")
    print("남은 손질: CHANGELOG 새 절의 요약 한 줄, README·CLAUDE.md 의 현재 단계")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("version", nargs="?", help="새 버전 (x.y.z)")
    parser.add_argument("--check", action="store_true", help="세 파일의 버전 일관성만 확인")
    parser.add_argument(
        "--date", default=datetime.date.today().isoformat(), help="CHANGELOG 절 날짜 (기본 오늘)"
    )
    args = parser.parse_args()
    if args.check:
        return check()
    if not args.version:
        parser.print_usage()
        return 1
    return bump(args.version, args.date)


if __name__ == "__main__":
    sys.exit(main())
