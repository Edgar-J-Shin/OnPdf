#!/usr/bin/env python3
"""편집한 C++ 파일에 clang-format 적용 훅 (PostToolUse, Edit|Write).

가이드라인 6 "커밋 전 바꾼 파일에만 clang-format -i" 를 자동화한다.
clang-format 이 없거나 대상이 C++ 파일이 아니면 조용히 통과한다.
"""
import json
import pathlib
import shutil
import subprocess
import sys

EXTENSIONS = {".cpp", ".cc", ".h", ".hpp", ".mm"}


def main() -> None:
    try:
        payload = json.load(sys.stdin)
    except Exception:
        sys.exit(0)
    file_path = (payload.get("tool_input") or {}).get("file_path", "")
    if not file_path:
        sys.exit(0)
    path = pathlib.Path(file_path)
    if path.suffix not in EXTENSIONS or not path.is_file():
        sys.exit(0)
    clang_format = shutil.which("clang-format")
    if not clang_format:
        sys.exit(0)
    subprocess.run([clang_format, "-i", str(path)], timeout=30, check=False)
    sys.exit(0)


if __name__ == "__main__":
    main()
