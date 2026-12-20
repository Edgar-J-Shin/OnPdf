#!/usr/bin/env python3
"""develop·main 직접 커밋·푸시 차단 훅 (PreToolUse, Bash).

git flow 규칙(CLAUDE.md "직접 push 금지")을 강제한다. 차단 대상:
- 보호 브랜치가 체크아웃된 상태의 `git commit`
- 보호 브랜치가 체크아웃된 상태의 refspec 없는 `git push`
- 브랜치와 무관하게 refspec 으로 보호 브랜치를 지목한 `git push ... origin main|develop`
태그 푸시(`git push origin v0.19.0`)와 작업 브랜치 푸시는 통과한다.
"""
import json
import re
import subprocess
import sys

PROTECTED = {"main", "develop"}


def current_branch() -> str:
    try:
        out = subprocess.run(
            ["git", "branch", "--show-current"], capture_output=True, text=True, timeout=10
        )
        return out.stdout.strip()
    except Exception:
        return ""


def block(reason: str) -> None:
    print(reason, file=sys.stderr)
    sys.exit(2)


def main() -> None:
    try:
        payload = json.load(sys.stdin)
    except Exception:
        sys.exit(0)
    command = (payload.get("tool_input") or {}).get("command", "")
    if "git" not in command:
        sys.exit(0)

    # 파이프·체인·줄로 나눈 각 조각이 실제 git 호출로 시작할 때만 본다
    # (커밋 메시지·PR 본문 heredoc 안의 "git push ..." 설명 문구를 명령으로 오인하지 않게)
    pieces = re.split(r"[;&|\n]+", command)
    branch = None
    for piece in pieces:
        piece = piece.strip()
        if not piece.startswith("git ") and not piece.startswith("git\t"):
            continue
        if re.search(r"\bgit\s+commit\b", piece):
            if branch is None:
                branch = current_branch()
            if branch in PROTECTED:
                block(
                    f"차단: 현재 브랜치가 '{branch}' 입니다. git flow 규칙상 develop·main 에는 "
                    "직접 커밋하지 않습니다 — 작업 브랜치를 분기한 뒤 커밋하세요 (CLAUDE.md Git/Release)."
                )
        push = re.search(r"\bgit\s+push\b([^\n]*)", piece)
        if push:
            args = push.group(1)
            # refspec 으로 보호 브랜치를 지목 (--delete 포함)
            if re.search(r"\b(main|develop)\b", args):
                block(
                    "차단: git push 가 main/develop 을 지목합니다. 보호 브랜치는 PR 머지로만 "
                    "바꿉니다 (CLAUDE.md Git/Release)."
                )
            # refspec 없는 push 는 현재 브랜치를 민다
            tokens = [t for t in args.split() if not t.startswith("-")]
            if len(tokens) <= 1:  # 원격 이름까지만 있고 refspec 없음
                if branch is None:
                    branch = current_branch()
                if branch in PROTECTED:
                    block(
                        f"차단: 현재 브랜치 '{branch}' 를 그대로 push 합니다. 보호 브랜치는 "
                        "PR 머지로만 바꿉니다 (CLAUDE.md Git/Release)."
                    )
    sys.exit(0)


if __name__ == "__main__":
    main()
