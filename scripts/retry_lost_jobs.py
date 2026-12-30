#!/usr/bin/env python3
"""러너 배정 실패로 취소된 CI·Release 잡을 다시 돌린다 (#105·#272·#439). `retry.yml` 이 부른다.

호스트 러너가 모자라면 잡이 15분 동안 러너를 기다리다 "The job was not acquired by Runner of type hosted
even after multiple attempts" 로 취소된다 — 코드와 무관하고 다시 돌리면 된다. 그런 잡(= 잃은 잡)만 다시 돌린다.

- 잃은 잡 판정: 러너를 받은 적 없이(runner_name 빈 값, 단계 0개) 600초 넘게 있다 취소됐거나, annotation 에
  "not acquired by Runner" 가 있다. annotation 은 실행 완료보다 늦게 달릴 수 있어(#272) 앞의 조건이 주 판정이고,
  600초 문턱은 사람이 대기 중 잡을 곧바로 취소한 것을 오인하지 않기 위한 것이다.
- 잃은 잡만 있으면 실패한 잡 전부를 다시 돌린다(`rerun-failed-jobs`). 진짜 실패가 섞여 있으면 그 실패는 다시 돌리지
  않고 잃은 잡 하나만 돌린다(`jobs/<id>/rerun`) — 남은 잃은 잡은 다음 시도가 끝날 때 다시 본다. 실행 중에는 다른 잡을
  다시 돌릴 수 없어 하나씩이다.
- 용량이 모자란 시간대는 한두 시간 이어져(#439: 한 실행에서 6회 연속) 곧바로 다시 돌리면 시도를 연달아 써 버린다 →
  두 번째 시도부터 간격을 두고(`retry_delay`), 기다리는 동안 사람이 다시 돌렸거나 같은 브랜치에 새 실행이 생겼으면
  그만둔다.
- 시도 `MAX_ATTEMPTS` 회에도 잃었으면 포기하고 알린다: 실행 요약·오류 annotation·연결된 PR 의 댓글, 이 잡은 실패로
  끝난다(조용히 멈춰 사람이 놓치지 않게).

환경 변수: REPO, RUN_ID, ATTEMPT, RUN_NAME, RUN_URL, PULL_REQUESTS(번호 JSON 목록), GITHUB_STEP_SUMMARY(선택).
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
import time
from dataclasses import dataclass, field
from datetime import datetime
from typing import Callable
from urllib.parse import quote

MAX_ATTEMPTS = 8
LOST_MIN_SECONDS = 600
FAILED_CONCLUSIONS = {"failure", "cancelled", "timed_out", "startup_failure"}
NOT_ACQUIRED = "not acquired by Runner"


def retry_delay(attempt: int) -> int:
    """시도 `attempt` 가 끝난 뒤 다시 돌리기 전에 기다릴 초. 첫 손실은 대개 바로 다시 돌리면 통과한다."""
    if attempt <= 1:
        return 0
    if attempt == 2:
        return 600
    if attempt == 3:
        return 1200
    return 1800


def parse_time(text: str | None) -> datetime | None:
    if not text:
        return None
    return datetime.fromisoformat(text.replace("Z", "+00:00"))


def never_acquired(job: dict) -> bool:
    """러너를 받은 적 없이 LOST_MIN_SECONDS 넘게 기다리다 끝난 잡인가."""
    if job.get("runner_name") or job.get("steps"):
        return False
    end = parse_time(job.get("completed_at"))
    start = parse_time(job.get("started_at")) or parse_time(job.get("created_at"))
    if end is None or start is None:
        return False
    return (end - start).total_seconds() >= LOST_MIN_SECONDS


def classify(jobs: list[dict], annotations_of: Callable[[int], list[str]]):
    """실패·취소된 잡을 (잃은 잡, 그 밖의 실패) 로 나눈다. annotation 은 필요한 잡만 읽는다."""
    lost: list[dict] = []
    other: list[dict] = []
    for job in jobs:
        if job.get("conclusion") not in FAILED_CONCLUSIONS:
            continue
        if job["conclusion"] == "cancelled" and (
            never_acquired(job) or any(NOT_ACQUIRED in m for m in annotations_of(job["id"]))
        ):
            lost.append(job)
        else:
            other.append(job)
    return lost, other


@dataclass
class Plan:
    action: str  # "none" | "rerun-failed" | "rerun-job" | "give-up"
    delay: int = 0
    job_id: int | None = None
    lost_names: list[str] = field(default_factory=list)


def make_plan(attempt: int, lost: list[dict], other: list[dict]) -> Plan:
    names = [job.get("name", str(job["id"])) for job in lost]
    if not lost:
        return Plan("none")
    if attempt >= MAX_ATTEMPTS:
        return Plan("give-up", lost_names=names)
    if other:
        return Plan("rerun-job", retry_delay(attempt), lost[0]["id"], names)
    return Plan("rerun-failed", retry_delay(attempt), None, names)


def skip_reason(run: dict, attempt: int, latest_run_id: int | None) -> str | None:
    """기다린 뒤 다시 돌리지 말아야 하면 그 이유."""
    if run.get("run_attempt") != attempt or run.get("status") != "completed":
        state = f"attempt {run.get('run_attempt')} ({run.get('status')})"
        return f"run is now at {state} — re-run already"
    if latest_run_id is not None and latest_run_id != run.get("id"):
        return f"superseded by run {latest_run_id} on the same branch"
    return None


def give_up_message(
    run_name: str, run_url: str, run_id: str, attempt: int, names: list[str]
) -> str:
    jobs = ", ".join(f"`{n}`" for n in names)
    return (
        f"`{run_name}` 실행({run_url})의 {jobs} 잡이 시도 {attempt}회째에도 러너를 받지 못해 취소됐습니다. "
        f"자동 재시도 상한({MAX_ATTEMPTS}회)이라 멈췄습니다 — 코드 문제가 아니므로 러너 용량이 돌아오면 "
        f"`gh run rerun {run_id} --failed` 로 다시 돌려 주세요 (#439)."
    )


def gh(*args: str) -> str:
    return subprocess.run(["gh", *args], check=True, capture_output=True, text=True).stdout


def gh_json(path: str):
    return json.loads(gh("api", path))


def summary(text: str) -> None:
    print(text)
    path = os.environ.get("GITHUB_STEP_SUMMARY")
    if path:
        with open(path, "a", encoding="utf-8") as f:
            f.write(text + "\n")


def main() -> int:
    repo = os.environ["REPO"]
    run_id = os.environ["RUN_ID"]
    attempt = int(os.environ["ATTEMPT"])
    run_name = os.environ.get("RUN_NAME", "")
    run_url = os.environ.get("RUN_URL", "")
    pulls = json.loads(os.environ.get("PULL_REQUESTS") or "[]")

    jobs = gh_json(f"repos/{repo}/actions/runs/{run_id}/jobs?filter=latest&per_page=100")["jobs"]

    def annotations_of(job_id: int) -> list[str]:
        notes = gh_json(f"repos/{repo}/check-runs/{job_id}/annotations")
        return [a.get("message", "") for a in notes]

    lost, other = classify(jobs, annotations_of)
    plan = make_plan(attempt, lost, other)
    print(f"{run_name} run {run_id} attempt {attempt}: lost {plan.lost_names}, "
          f"other failures {[j.get('name') for j in other]} → {plan.action}")

    if plan.action == "none":
        print("no runner-capacity cancellations — nothing to retry")
        return 0

    if plan.action == "give-up":
        message = give_up_message(run_name, run_url, run_id, attempt, plan.lost_names)
        summary(message)
        print(f"::error::{message}")
        for number in pulls:
            gh("api", "-X", "POST", f"repos/{repo}/issues/{number}/comments",
               "-f", f"body={message}")
        return 1

    if plan.delay:
        print(f"waiting {plan.delay} s before re-running (attempt {attempt})")
        sys.stdout.flush()
        time.sleep(plan.delay)

    run = gh_json(f"repos/{repo}/actions/runs/{run_id}")
    latest = gh_json(
        f"repos/{repo}/actions/workflows/{run['workflow_id']}/runs"
        f"?branch={quote(run['head_branch'], safe='')}&event={run['event']}&per_page=1"
    )["workflow_runs"]
    reason = skip_reason(run, attempt, latest[0]["id"] if latest else None)
    if reason:
        summary(f"not re-running run {run_id}: {reason}")
        return 0

    if plan.action == "rerun-failed":
        gh("api", "-X", "POST", f"repos/{repo}/actions/runs/{run_id}/rerun-failed-jobs")
        lost_text = ", ".join(plan.lost_names)
        summary(f"re-ran the failed jobs of run {run_id} ({lost_text} lost a runner)")
    else:
        gh("api", "-X", "POST", f"repos/{repo}/actions/jobs/{plan.job_id}/rerun")
        summary(f"re-ran job {plan.job_id} of run {run_id} only — the other failures are real "
                f"and are not retried")
    return 0


if __name__ == "__main__":
    sys.exit(main())
