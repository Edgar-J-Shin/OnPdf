#!/usr/bin/env python3
"""retry_lost_jobs 의 판정 단위 테스트 (#439). `python3 -m unittest discover -s scripts -p '*_test.py'`."""

import unittest

import retry_lost_jobs as r


def job(job_id, conclusion, *, runner="", steps=0, created="2026-12-28T18:58:00Z",
        started=None, completed="2026-12-28T19:13:00Z", name=None):
    return {
        "id": job_id,
        "name": name or f"job{job_id}",
        "conclusion": conclusion,
        "runner_name": runner,
        "steps": [{}] * steps,
        "created_at": created,
        "started_at": started,
        "completed_at": completed,
    }


def no_annotations(_job_id):
    return []


class NeverAcquired(unittest.TestCase):
    def test_waited_fifteen_minutes_without_runner(self):
        self.assertTrue(r.never_acquired(job(1, "cancelled")))

    def test_started_at_is_used_when_present(self):
        late_start = job(1, "cancelled", started="2026-12-28T19:05:00Z")
        self.assertFalse(r.never_acquired(late_start))  # 8분

    def test_human_cancel_while_queued_is_not_lost(self):
        quick = job(1, "cancelled", completed="2026-12-28T19:01:00Z")
        self.assertFalse(r.never_acquired(quick))

    def test_job_that_ran_is_not_lost(self):
        self.assertFalse(r.never_acquired(job(1, "cancelled", runner="GitHub Actions 1")))
        self.assertFalse(r.never_acquired(job(1, "cancelled", steps=3)))

    def test_missing_times(self):
        self.assertFalse(r.never_acquired(job(1, "cancelled", completed=None)))
        self.assertFalse(r.never_acquired(job(1, "cancelled", created=None)))


class Classify(unittest.TestCase):
    def test_splits_lost_from_real_failures(self):
        jobs = [
            job(1, "success", runner="a", steps=20),
            job(2, "cancelled", name="macos-arm64"),
            job(3, "failure", runner="b", steps=22, name="windows-x64"),
            job(4, "skipped"),
        ]
        lost, other = r.classify(jobs, no_annotations)
        self.assertEqual([j["id"] for j in lost], [2])
        self.assertEqual([j["id"] for j in other], [3])

    def test_annotation_marks_lost(self):
        quick = job(5, "cancelled", completed="2026-12-28T19:00:00Z")
        msgs = {5: ["The job was not acquired by Runner of type hosted "
                    "even after multiple attempts"]}
        lost, other = r.classify([quick], lambda i: msgs.get(i, []))
        self.assertEqual([j["id"] for j in lost], [5])
        self.assertEqual(other, [])

    def test_annotations_read_only_when_needed(self):
        asked = []

        def annotations_of(job_id):
            asked.append(job_id)
            return []

        r.classify([job(1, "cancelled"), job(2, "failure", runner="x", steps=4),
                    job(3, "cancelled", completed="2026-12-28T19:00:00Z")], annotations_of)
        self.assertEqual(asked, [3])

    def test_failure_with_not_acquired_text_is_not_lost(self):
        failed = job(6, "failure", runner="x", steps=10)
        lost, other = r.classify([failed], lambda _i: [r.NOT_ACQUIRED])
        self.assertEqual(lost, [])
        self.assertEqual(len(other), 1)


class MakePlan(unittest.TestCase):
    lost = [job(2, "cancelled", name="macos-arm64")]
    real = [job(3, "failure", runner="b", steps=22)]

    def test_nothing_lost(self):
        self.assertEqual(r.make_plan(1, [], self.real).action, "none")
        self.assertEqual(r.make_plan(r.MAX_ATTEMPTS, [], []).action, "none")

    def test_only_lost_reruns_failed_jobs_at_once(self):
        plan = r.make_plan(1, self.lost, [])
        self.assertEqual((plan.action, plan.delay), ("rerun-failed", 0))
        self.assertEqual(plan.lost_names, ["macos-arm64"])

    def test_real_failure_is_not_retried(self):
        plan = r.make_plan(2, self.lost + [job(7, "cancelled")], self.real)
        self.assertEqual((plan.action, plan.job_id, plan.delay), ("rerun-job", 2, 600))

    def test_gives_up_at_the_cap(self):
        self.assertEqual(r.make_plan(r.MAX_ATTEMPTS - 1, self.lost, []).action, "rerun-failed")
        plan = r.make_plan(r.MAX_ATTEMPTS, self.lost, [])
        self.assertEqual(plan.action, "give-up")
        self.assertEqual(plan.lost_names, ["macos-arm64"])

    def test_delays_grow_then_stay(self):
        self.assertEqual([r.retry_delay(a) for a in range(1, 8)],
                         [0, 600, 1200, 1800, 1800, 1800, 1800])


class SkipReason(unittest.TestCase):
    sample = {"id": 10, "run_attempt": 3, "status": "completed"}

    def test_still_ours(self):
        self.assertIsNone(r.skip_reason(self.sample, 3, 10))
        self.assertIsNone(r.skip_reason(self.sample, 3, None))

    def test_someone_reran_while_waiting(self):
        self.assertIn("attempt 4", r.skip_reason({**self.sample, "run_attempt": 4}, 3, 10))
        self.assertIn("in_progress", r.skip_reason({**self.sample, "status": "in_progress"}, 3, 10))

    def test_newer_run_on_branch(self):
        self.assertIn("superseded", r.skip_reason(self.sample, 3, 11))


class GiveUpMessage(unittest.TestCase):
    def test_names_run_jobs_and_command(self):
        text = r.give_up_message("CI", "https://example.invalid/run/5", "5", 8, ["macos-arm64"])
        for part in ("`CI`", "https://example.invalid/run/5", "`macos-arm64`", "8회째",
                     "gh run rerun 5 --failed", "#439"):
            self.assertIn(part, text)


if __name__ == "__main__":
    unittest.main()
