# OnPdf

PDFium 기반의 가볍고 빠른 Windows·macOS용 오픈소스 PDF 뷰어·편집기입니다.

> 현재 단계: **v0.23.2** — [Releases](https://github.com/Edgar-J-Shin/OnPdf/releases) 에서 Windows 설치 파일·무설치 zip 과 macOS DMG(Apple Silicon·Intel, macOS 13 이상)를 받을 수 있습니다. 계획한 기능은 모두 들어갔고(0.23.2: qpdf·PDFium 보안·안정성 갱신, 문단 편집기 줄바꿈 수정; 0.23.1: 편집 뒤 다른 쪽 주석이 안 보이던 문제 수정; 0.23.0: 텍스트 상자·타자기, 선·화살표, 도장 주석, 펜 획 일부 지우기, 영역을 그림으로 복사; 0.22.0: 주석 답글·검토 상태, 쪽을 이미지로 내보내기, 화면 끌기, 저장하지 않은 편집 복구, 도면 렌더·저장 속도; 0.21.0: Mac App Store 판 빌드 — 샌드박스 저장·최근 문서 북마크; 0.20.0: 새 화면 — 상단 바·작업 탭·문서 위 텍스트 편집기·시작 화면, 새 PDF 만들기·이미지 쪽 넣기·실행 취소 이력 점프, macOS 서명·공증; 0.19.0: 이미지 워터마크·로마 숫자 쪽 번호·범위별 꾸밈; 0.18.1: 리뷰 정리 — 비ASCII 암호 RC4 문서·책갈피 이름·목차 줄 오인·꾸밈 대화상자 속도; 0.18.0: 쪽 번호·머리말·꼬리말·워터마크; 0.17.0: 목차(책갈피) 추가·이름 바꾸기·옮기기·삭제; 0.16.0: 가운데·오른쪽 맞춤 문단 고치기·늘어난 문단 아래 내용 함께 내리기; 0.15.0: 여러 줄 문단을 한 번에 고치고 다시 줄바꿈(왼쪽·양쪽 맞춤); 0.14.0: 서식(굵게·글꼴·크기·색·자간)을 지키는 줄 수정; 0.13.0: 리댁션·주석 옮기기·아이콘 도구 막대; 0.12.1: PDFium chromium/8193; 0.12.0: 병합·분할 결과에 암호·권한; 0.11.0: 디자인 시스템·라이트/다크 모양 설정; 0.10.1: 권한 암호가 있는 문서의 보안 변경 수정; 0.10.0: 문서 암호·권한 설정; 0.9.2: 텍스트 상자 글꼴 이름의 서브셋 표시; 0.9.1: 여러 쪽 같은 이름 폼 칸 모양 수정; 0.9.0: 폼 한글 값 글꼴 임베딩·빈 서명 칸 일반 저장; 0.8.2: Qt 6.11 로 빌드; 0.8.0: 렌더 자식 프로세스 기본 켬; 0.7.0: 렌더 자식 프로세스; 0.6.0: 설정 화면·충돌 보고), **v1.0** 은 코드 서명·공증과 실기기·타 뷰어 검증이 끝나면 냅니다(설정 화면·충돌 보고는 1.1). 변경 내역은 [CHANGELOG.md](CHANGELOG.md) 를 참고하세요.

## 목표

- 100쪽 문서를 1초 안에 첫 화면 표시, 스크롤 중 끊김 없음
- 열기·저장 왕복 후 깨지는 파일 0건
- 저장한 파일이 Adobe Reader, Chrome, Edge 에서 동일하게 보임
- 한글 문서에서 텍스트 추가·수정 시 글자 깨짐 없음
- 리댁션으로 지운 글자·이미지는 복사·검색·추출로 되살아나지 않음 (/ActualText 같은 대체 문자열도 함께 제거; 벡터 경로·쪽 밖 문자열은 범위 밖 — 덮개만)

## 로드맵

| 단계 | 내용 | 버전 |
|---|---|---|
| M0 | 저장소, CMake, PDFium 연결, 첫 쪽 표시 | 완료 |
| M1 | 뷰어: 연속 스크롤, 확대·축소, 검색, 썸네일, 목차, 인쇄 | v0.1 (완료) |
| M2 | 주석, 페이지 조작(회전·삭제·재배열·병합·분할), 저장, 실행 취소 | v0.2 (완료) |
| M3 | 텍스트·이미지 추가, 객체 편집, 폼 채우기, 폰트 임베딩 | v0.3 (완료) |
| M4 | 기존 텍스트 줄 단위 수정, 서식 변경, 시스템 글꼴 대체, 폭 맞춤 | v0.5 (완료) |
| M5 | 배포물 자동 생성, 다국어, 인쇄 미리보기, 자간 유지, Windows 설치기, macOS x64·13 (v0.5.3 완료) · 악성 PDF 완화, 왕복 코퍼스 260개 (v0.5.4 완료) · 코드 서명·공증, 실기기 검증 → v1.0 | v1.0 |
| 1.1 | 설정 화면·설정 저장 (완료) · 충돌 보고 (완료) | v1.1 |
| 1.2 | 렌더 자식 프로세스 — PDF 크래시·멈춤에서 앱이 살아남음 (완료, 기본 켬) | v1.2 |

자세한 계획은 [pdf-editor-plan.md](pdf-editor-plan.md) 를 참고하세요.

## 기술 스택

- C++23, CMake + vcpkg, Ninja
- [PDFium](https://pdfium.googlesource.com/pdfium/) ([pdfium-binaries](https://github.com/bblanchon/pdfium-binaries) 사전 빌드)
- [qpdf](https://github.com/qpdf/qpdf), Qt 6 Widgets (동적 링크), HarfBuzz + FreeType
- GoogleTest, GitHub Actions

## 설치

[Releases](https://github.com/Edgar-J-Shin/OnPdf/releases) 에서 내려받습니다.

- **Windows x64**: `OnPdf-<버전>-windows-x64-setup.exe` 를 실행합니다(권장 — 관리자 권한 없이 사용자 폴더에 설치, 시작 메뉴·"연결 프로그램" 등록, 앱 및 기능에서 제거). 설치 없이 쓰려면 `OnPdf-<버전>-windows-x64.zip` 을 풀고 `onpdf_app.exe` 를 실행합니다. 코드 서명 인증서가 아직 없어 SmartScreen 경고가 뜨면 "추가 정보 → 실행" 을 누르세요. "PDF 파일을 OnPdf 로 열기" 를 켜도 Windows 가 기본 앱 확인을 요청할 수 있습니다(설정 → 앱 → 기본 앱).
- **macOS 13 이상**: Apple Silicon 은 `OnPdf-<버전>-macos-arm64.dmg`, Intel Mac 은 `OnPdf-<버전>-macos-x64.dmg` 를 열어 `OnPdf.app` 을 응용 프로그램 폴더로 끌어 놓습니다. 0.20.0 부터는 Developer ID 로 서명·공증되어 경고 없이 열립니다(그 전 빌드는 처음 한 번 Control-클릭 → "열기").
- 내려받은 파일은 같은 릴리스의 `SHA256SUMS.txt` 로 확인할 수 있습니다. macOS 는 서명·공증을 켰고, Windows 코드 서명은 인증서가 준비되면 켭니다([docs/signing.md](docs/signing.md)).

## 빌드

```bash
# 사전 준비: cmake ≥ 3.25, ninja, vcpkg (full clone) + export VCPKG_ROOT=<vcpkg 경로>
python3 third_party/fetch_pdfium.py          # PDFium 바이너리 다운로드 (third_party/pdfium/<platform>/)
python3 third_party/fetch_fonts.py           # 번들 글꼴 Noto Sans KR 다운로드 (third_party/fonts/, 텍스트 추가 도구)
python3 testdata/gen/fetch_corpus.py         # 왕복 테스트 코퍼스 261개 다운로드 (testdata/corpus/, 선택 — 없으면 해당 테스트는 건너뜀)
cmake --preset dev
cmake --build --preset dev
ctest --preset dev
./build/dev/bin/onpdf_cli render some.pdf page0.png

# Qt 앱 (Qt 6.7 이상 + Linguist 도구 필요. macOS: brew install qt && export QT_ROOT=$(brew --prefix qt))
cmake --preset dev-app && cmake --build --preset dev-app
./build/dev-app/bin/onpdf_app some.pdf
```

## 저장소 구조

```
core/         문서 모델, 렌더 캐시, PDFium·qpdf 래퍼 (Qt 의존 없음)
edit/         명령(Command), 실행 취소, 텍스트 블록 모델, 폰트 매니저
app/          Qt UI
cli/          렌더·병합·검증용 명령줄 도구
tests/        단위 테스트, 렌더링 회귀 테스트
testdata/     테스트 PDF (라이선스가 명확한 파일만)
third_party/  PDFium 바이너리 다운로드 스크립트
docs/         설계 문서, 기여 가이드, 서명·공증 설정(signing.md)
```

## 문제 신고

앱이 예기치 않게 종료되면 다음 실행 때 어떤 파일을 여는 중이었는지와 함께 안내가 뜹니다. 안내 창(또는 도움말 > 보고 폴더 열기)의 보고 폴더에 기록 파일(신호·스택·버전)과 Windows 미니덤프가 남습니다. 그 파일을 첨부해 주세요. "이슈 올리기" 는 버전·OS·PDFium 판을 미리 채운 GitHub 이슈를 엽니다(PDF 파일 자체는 올라가지 않습니다 — 공유할 수 있을 때만 직접 첨부).

## 기여

git flow 로 운영합니다. `develop` 이 기본 브랜치이고 `main` 은 릴리스 전용입니다.
작업은 이슈를 먼저 만든 뒤 `feature/<이슈번호>-<설명>` 브랜치에서 진행하고, `develop` 으로 PR 을 보냅니다.
PR 은 CI(Windows·macOS·Linux) 통과 후 머지합니다.

## 라이선스

[Apache License 2.0](LICENSE). PDFium, qpdf, FreeType, HarfBuzz 는 각자의 허용적 라이선스를, Qt 는 LGPL v3 조건(동적 링크)을 따릅니다.
