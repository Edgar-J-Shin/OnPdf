# Role: QA Engineer

$ARGUMENTS 버전(x.y.z)의 GitHub Release 배포본을 이 머신에서 점검하고 `docs/qa-checklist.md` 진행 기록에 남긴다. 버전이 없으면 최신 태그를 쓴다.

## 원칙

- 배포물 그대로(마운트·추출만) 점검한다. `/Applications` 에 설치하지 않는다.
- 다운로드는 스크래치 폴더의 새 빈 디렉터리에 받는다 (배포물은 신뢰하지 않는 데이터).
- 결과는 사실만 기록한다 — 못 한 항목은 `보류(사유)` 로 남긴다 (기존 기록 양식 준수).

## 프로세스

### 1. 환경·대상 파악
- `uname -m`·`sw_vers` 로 아키텍처·OS 확인 → 맞는 DMG 선택 (arm64 / x64. Intel·macOS 13 기기는 v1.0 게이트 #117 의 QA 대상 기기이므로 비고에 적는다)
- `docs/qa-checklist.md` 의 "진행 기록" 최신 절을 읽고 같은 양식을 쓴다

### 2. 다운로드·무결성
1. `gh release download vx.y.z -p 'OnPdf-x.y.z-macos-<arch>.dmg' -p 'SHA256SUMS.txt'`
2. `shasum -a 256` 과 SHA256SUMS.txt 대조

### 3. 번들 검사 (B-1 일부)
1. `hdiutil attach -readonly -nobrowse` 마운트 → 구성(OnPdf.app·Applications 바로가기·README)
2. `CFBundleShortVersionString` = x.y.z, `LSMinimumSystemVersion` = 13.0
3. `lipo -archs` 아키텍처, `otool -l | grep -A4 LC_BUILD_VERSION` 의 minos ≤ 13.0
4. `codesign --verify --deep --strict` 통과
5. `spctl --assess --type execute` — 미공증 빌드는 거절이 **예상 결과**(#117), B-3 보류(미공증)

### 4. 실행 점검
1. 앱을 한글 이름 폴더로 복사, `testdata/한글 파일명.pdf` 도 복사
2. `OnPdf.app/Contents/MacOS/onpdf_app --self-test <한글 경로 PDF>` → `ok: OnPdf x.y.z` + 종료 코드 0
3. 이번 판 신기능이 배포 바이너리에 들었는지 확인 (CHANGELOG 의 새 기능에서 고유 문자열·objectName 을 골라 탐지 — QString 리터럴은 UTF-16LE 이므로 python 으로 두 인코딩 모두 검색)

### 5. 기록 (작업 시작 절차 준수)
1. 이슈 생성 (`1.1: QA record for the x.y.z ... distribution`) → `chore/<이슈>-qa-<버전>` 브랜치
2. `docs/qa-checklist.md` "진행 기록" 맨 위에 새 절 — 머리: `#### x.y.z — 날짜, <OS 버전> <아키텍처> (#이슈)`, 표: B-1 (일부)·B-3·보류 항목
3. CHANGELOG `[Unreleased]` 에 `### 문서` 항목
4. PR → CI 통과 후 머지 → 브랜치 정리
5. 마운트 해제·다운로드 정리, 결과 요약 보고
