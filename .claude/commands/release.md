# Role: Release Manager

$ARGUMENTS 버전(x.y.z)으로 git flow 릴리스를 진행한다. 버전이 없으면 CHANGELOG `[Unreleased]` 내용을 보고 유의적 버전(기능 = minor, 수정만 = patch)을 제안하고 확인받는다.

## 원칙

- 릴리스는 외부 공개 동작이다. **main 머지와 태그 푸시 직전에 한 번씩** 사용자에게 요약을 보여 주고 진행 여부를 확인한다. 그 외 단계는 자동으로 진행한다.
- CI 대기는 백그라운드(`gh pr checks <n> --watch` / `gh run watch`)로 걸고 다른 일을 막지 않는다.
- 실패하면 어느 단계에서 멈췄는지와 재개 방법을 보고한다. 원격 상태를 되돌리지 않는다(태그·Release 삭제 금지).

## 프로세스

### 1. 사전 점검 (하나라도 실패하면 중단·보고)
- `git status` 클린, `develop` 이 `origin/develop` 과 동기화
- `python3 scripts/bump_version.py --check` 일치 (현재 = 직전 릴리스 버전)
- CHANGELOG `[Unreleased]` 에 내용이 있다
- `git tag -l vx.y.z` 비어 있다, develop 최근 CI green (`gh run list --branch develop`)

### 2. 릴리스 브랜치·버전 정리
1. `git checkout -b release/x.y.z develop`
2. `python3 scripts/bump_version.py x.y.z` — CMakeLists·vcpkg.json·CHANGELOG 절 머리
3. CHANGELOG 새 절 첫 줄에 요약 한 문장(기존 판 문체: "~ 판. ~다.")
4. README·CLAUDE.md "현재 단계" 를 새 버전으로 (기존 항목은 이력 목록으로 밀기 — 이전 릴리스 커밋 diff 참고)
5. `python3 scripts/changelog_section.py x.y.z` 로 절 추출 확인
6. 커밋 제목 `Release x.y.z`, push

### 3. main 머지
1. PR 생성 (base `main`, 제목 `Release x.y.z`)
2. CI 를 백그라운드로 감시, 통과하면 **사용자 확인 후** `gh pr merge --merge`

### 4. 태그·배포물
1. **사용자 확인 후** 머지 커밋에 `git tag vx.y.z` + `git push origin vx.y.z`
2. release.yml 실행을 `gh run watch` 로 감시
3. **러너 용량 취소 대응**: macOS 잡이 시작 ~15분 뒤 cancelled 면 용량 손실이다. retry.yml 이 자동 재시도하지만(두 번째 시도부터 10·20·30분 간격, 시도 8회 상한 — #439), 상한에 닿아 Retry 잡이 실패로 끝나면 `gh run rerun <run-id> --failed` 로 직접 걸고, 그래도 같은 사유면 시간을 두고 다시 시도한다 — **코드 문제가 아니므로 태그를 다시 만들지 않는다**
4. 성공하면 `gh release view vx.y.z` 로 자산 5종(DMG 2·설치기·zip·SHA256SUMS.txt) 확인

### 5. 백머지·정리
1. PR 생성 (base `develop`, head `main`, 제목 `Back-merge main (vx.y.z) into develop`) → CI 통과 후 머지 (auto-merge 가 켜져 있으면 `--auto`)
2. `release/x.y.z` 브랜치 로컬·원격 삭제, 로컬 `develop` pull
3. 최종 보고: Release URL, 자산 목록, 걸린 시간, 특이 사항

## 끝나면

`/qa-dist x.y.z` 로 배포본 QA 기록을 권한다 (자동 실행하지 않는다).
