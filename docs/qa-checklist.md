# v1.0 수동 QA 체크리스트 (#117 ②)

v1.0 게이트 #117 의 두 번째 조건 "실기기·타 뷰어 수동 QA" 를 사람이 직접 돌리는 절차다. 자동 테스트가 매 PR·릴리스에서 이미 확인하는 것(아래 "자동으로 확인되는 것")은 넣지 않았다. 각 항목은 **절차 → 기대 결과** 이고, 결과는 맨 끝 "기록" 표에 적는다.

**통과 기준**: A~G 의 모든 항목이 두 플랫폼(해당하는 쪽)에서 `통과`, 또는 `실패` 가 전부 이슈로 올라가 있고 v1.0 차단(blocking)으로 판정된 것이 없을 때 #117 ② 를 체크한다. 서명·공증(#117 ①)이 켜진 **그 빌드**로 돈다 — 서명 전 빌드로 통과한 항목은 B-3·B-4·A-7 을 다시 한다.

## 준비물

| 종류 | 필요한 것 | 비고 |
|---|---|---|
| Windows 기기 | Windows 10 x64 1대, Windows 11 x64 1대 (VM 가능) | 그중 하나는 **한글 사용자 이름 계정**(예: `홍길동`)으로 로그인 — 경로 `C:\Users\홍길동\…` |
| Mac 기기 | Intel Mac + macOS 13 (최소 지원 판), Apple Silicon Mac (최신 macOS) | Intel 이 없으면 Apple Silicon 에서 x64 DMG 를 Rosetta 로 — 기록에 "Rosetta" 라고 적는다 |
| 프린터 | 실제 프린터 1대(양면 가능하면 좋다) + PDF 프린터(Microsoft Print to PDF / macOS "PDF 로 저장") | |
| 타 뷰어 | Adobe Acrobat Reader(최신), Chrome, Edge(Windows), macOS 미리보기 | 저장본 표시 비교용 |
| 배포물 | 같은 릴리스의 `…-windows-x64-setup.exe`, `…-windows-x64.zip`, `…-macos-arm64.dmg`, `…-macos-x64.dmg`, `SHA256SUMS.txt` | 받은 뒤 `SHA256SUMS.txt` 와 대조(`certutil -hashfile … SHA256` / `shasum -a 256 …`) |
| 테스트 PDF | 저장소 `testdata/` 의 아래 파일 + **실제 문서 2개 이상**(스캔본 1, 한글 텍스트 문서 1) | 실제 문서는 라이선스 무관 — 저장소에 넣지 않는다 |

쓰는 testdata 파일(`python3 testdata/gen/make_all.py` 또는 저장소 체크아웃):
`simple.pdf`, `korean-embedded.pdf`, `korean-system-font.pdf`, `text-lines-basic.pdf`, `text-lines-type3.pdf`, `text-lines-kern.pdf`, `form-fields.pdf`, `annotations.pdf`, `bookmarks.pdf`, `large-1000.pdf`, `mixed-sizes.pdf`, `scanned.pdf`, `encrypted-aes256.pdf`(암호 `user`), `print-flags.pdf`, `print-low-res.pdf`, `signed-dummy.pdf`, `pattern-bomb.pdf`, `truncated.pdf`, `한글 파일명.pdf`. JPX 크래시 재현에는 pdf.js 의 `jpx_numcomps.pdf`(코퍼스 밖, #125).

## 자동으로 확인되는 것 (수동 QA 에서 뺀다)

- 배포물 `--self-test`(첫 쪽 렌더·번들 글꼴·qpdf·렌더 자식 자기 재실행, 한글 경로) — 릴리스 워크플로우가 4종 모두 돌린다
- Windows 설치기 리허설: 조용한 설치 → 설치본 self-test → 레지스트리(ProgId·OpenWithProgids·Applications) → 조용한 제거 → 폴더·키 잔여 없음
- macOS 번들의 아키텍처·minos ≤ 13.0·`LSMinimumSystemVersion`·번들 밖 의존 없음
- 렌더 회귀(기준 PNG, 자식 경로 포함), 왕복 코퍼스 260개, 단위·앱 테스트, 번역 누락(`i18n_check`)
- **독립 엔진(Poppler) 표시**(#173, CI linux-x64 의 `onpdf_compat_tests`): E-1(줄 수정 — 추출에 새 문장이 단어 그대로, 글자 사이 공백 없음)·E-2(한글 텍스트 상자, 회전 쪽 — 추출 한글·글꼴 임베딩·ToUnicode)·E-3(주석)·E-4(CFF 대체 글꼴 — `CID Type 0C` 임베딩·추출)·E-5/5b(폼 한글 — 비임베딩 CID 없음, 칸에 글자)·E-6(쪽 편집)·E-7(이미지)의 저장본을 `pdftoppm` 렌더(PDFium 과 블록 평균 비교)·`pdftotext`·`pdffonts` 와 Poppler 문법 경고로 확인
- **macOS 미리보기 엔진(CoreGraphics·PDFKit) 표시**(#179, CI macos-arm64 의 같은 `onpdf_compat_tests`): 위 E-1~E-7 저장본을 미리보기·Safari·Quick Look 이 쓰는 PDFKit 으로 렌더(주석·폼 칸 포함, PDFium 과 블록 비교)하고, OnPdf 가 넣은 글자 자리에 잉크가 있는지(CFF charset 회귀 #73 은 그 줄만 사라진다 — Poppler 는 못 잡는다)·PDFKit 추출에 넣은 문장이 있는지 확인. 그래서 E 절은 **Adobe Reader**(그리고 Firefox) 화면과, 미리보기는 **CI 러너와 다른 macOS 판(13 등)에서 한 번 훑기**만 남는다. 수동 확인용 저장본은 `ONPDF_COMPAT_KEEP=<폴더> ./build/dev/bin/onpdf_compat_tests` 로 만들 수 있다
- **암호 저장본**(#191, 같은 `onpdf_compat_tests`): 문서 보안으로 ASCII 열기 암호·권한 암호·복사 금지·인쇄 저품질을 건 저장본을 Poppler·PDFKit 이 열기 암호로 렌더·한글 추출(암호 없이는 실패), 복사 금지·인쇄 허용·AES-256 을 확인. **한글 열기 암호는 Poppler 는 열고 PDFKit(macOS 미리보기·Safari)은 못 연다** — Apple 의 한계라 기대값으로 고정했고, 앱은 비ASCII 암호에 경고를 띄운다. 그래서 E-9 는 Adobe Reader 만 본다
- 한글·**이모지·공백** 경로의 열기·저장·병합·분할(단위) + 배포물 self-test(Windows zip·설치본·macOS, #173)
- 렌더 자식이 부모(앱)를 잃으면 끝나는지(macOS·Linux, `RenderChild.ExitsWhenParentIsKilled`) — Windows 는 Job 개체
- **직전 공개 릴리스 → 새 판 업그레이드**(release.yml, #173): 설치 버전(DisplayVersion)이 새 판, 사용자 설정 키 유지, 이전 판에만 있던 파일 잔여 없음

## A. Windows 설치·제거 (Windows 10 과 11 각각)

| ID | 절차 | 기대 결과 |
|---|---|---|
| A-1 | `…-setup.exe` 두 번 클릭 → 기본값(현재 사용자만)으로 설치 | UAC 없이 설치. 시작 메뉴에 OnPdf. 첫 화면에 "서명 없음" 안내가 **없다**(서명 빌드). 설치 폴더 `%LocalAppData%\Programs\OnPdf` |
| A-2 | 제거 뒤 다시 설치하되 "모든 사용자" 선택 | UAC 가 뜨고 `C:\Program Files\OnPdf` 에 설치. 다른 계정으로 로그인해도 시작 메뉴에 보인다 |
| A-3 | 탐색기에서 `.pdf` 오른쪽 클릭 → 연결 프로그램 | 목록에 **OnPdf** 가 있고 고르면 그 파일이 열린다. 아이콘이 OnPdf 아이콘 |
| A-4 | 제거 → 설치 때 "PDF 파일을 OnPdf 로 열기" 작업을 **켜고** 설치 → `.pdf` 두 번 클릭 | OnPdf 로 열리거나, Windows 가 기본 앱 확인(UserChoice)을 요청해 OnPdf 를 고르면 열린다(작업 설명이 "확인을 요청할 수 있습니다" 라고 말한다). 설정 → 앱 → 기본 앱에서 `.pdf` 에 OnPdf 가 후보로 보인다 |
| A-5 | 이전 판을 **대화형으로** 설치(기본값) → 새 판 설치기를 두 번 클릭 | 조용한 업그레이드는 release.yml 이 확인한다(#173) — 여기서는 대화형 설치기 화면(이전 판 제거 진행, 완료 화면)이 매끄럽고 최근 파일·창 위치가 남는지만 본다 |
| A-6 | 설정 → 앱 → 설치된 앱에서 OnPdf 제거 | 폴더·시작 메뉴·`HKCU\Software\Classes\OnPdf.Document` 가 사라지고, 다른 프로그램의 `.pdf` 연결은 건드리지 않는다. 사용자 설정 키는 남아도 된다(의도) |
| A-7 | 한글 사용자 이름 계정에서 A-1·A-3 반복 + `C:\Users\홍길동\Documents\한글 파일명.pdf` 열기·저장·인쇄 미리보기 | 전부 정상. 충돌 보고 폴더(`%LocalAppData%\OnPdf\OnPdf\crash-reports`)도 한글 경로에서 동작 |
| A-8 | `…-setup.exe`·zip 의 `onpdf_app.exe` 속성 → 디지털 서명 | 서명자 이름·타임스탬프가 보인다. 두 번 클릭 때 SmartScreen "알 수 없는 게시자" 가 **아니다**(평판이 쌓이기 전이면 경고가 뜰 수 있다 — 서명자 이름이 맞으면 통과로 기록하고 비고에 적는다) |
| A-9 | zip 을 바탕화면에 풀고 `onpdf_app.exe` 실행, PDF 를 exe 위로 끌어 놓기 | 설치 없이 열린다. 작업 관리자에 `onpdf_app.exe` 둘(부모 + `--render-child`) |

## B. macOS 설치·실행 (Apple Silicon + Intel/macOS 13)

| ID | 절차 | 기대 결과 |
|---|---|---|
| B-1 | arm64 DMG 열기 → OnPdf.app 을 Applications 로 끌기 → 두 번 클릭 | Control-클릭 우회 없이 바로 열린다(공증 빌드). 첫 실행 "인터넷에서 받은 앱" 확인만 |
| B-2 | **Intel Mac + macOS 13.x** 에서 x64 DMG 로 B-1 반복 | 열리고 `simple.pdf`·`korean-embedded.pdf` 렌더 정상. "이 Mac 에서 열 수 없음" 이 뜨면 실패 |
| B-3 | 터미널에서 `docs/signing.md` "검증" 의 `codesign -dv --verbose=4`, `spctl --assess --type execute -vv`, `xcrun stapler validate` | Developer ID Application, `runtime` 플래그, `accepted source=Notarized Developer ID`, staple OK |
| B-4 | 앱을 띄우고 활동 상태 보기에서 프로세스 이름 `onpdf_app` 검색 → `jpx_numcomps.pdf` 열기 | 프로세스가 **둘**(부모 + 자식, 인수 `--render-child`). JPX 파일: 앱은 살아 있고 1초 안에 상태 표시줄 "렌더 프로세스가 비정상 종료되어 다시 시작" 뒤 그 쪽만 "표시할 수 없습니다". hardened runtime 에서 자기 재실행이 막히면 "별도 렌더 프로세스를 시작할 수 없어…" 가 뜨고 설정이 꺼진다 — **실패**로 기록(서명 옵션 수정 필요) |
| B-5 | 앱 종료 뒤 활동 상태 보기 다시 확인 (정상 종료 — 강제 종료 경우는 자동 테스트) | `--render-child` 프로세스가 남지 않는다 |
| B-6 | Retina 와 외장(1x) 모니터 사이로 창을 옮기며 스크롤·확대 | 흐릿한 타일이 금방 선명한 타일로 바뀌고 썸네일도 다시 그려진다 |
| B-7 | 시스템 설정 → 일반 → 언어를 영어로 → 앱 재실행 | 메뉴·대화상자가 영어. 한국어로 되돌리면 한국어(F 절) |

## C. 기능 스모크 (두 플랫폼 각각, 설치본으로)

각 항목은 한 번씩만 돌린다. 세부 동작은 자동 테스트가 덮으므로 **눈으로 보이는 결과**만 확인한다.

| ID | 절차 | 기대 결과 |
|---|---|---|
| C-1 | `large-1000.pdf` 열기 → 끝까지 빠르게 스크롤, 확대·축소, 쪽 번호 입력 이동 | 첫 화면 1초 안. 빈 화면 없이 미리보기 → 선명한 타일. 끊김 없음 |
| C-2 | `bookmarks.pdf` 사이드바(F4) 목차·썸네일 클릭, 검색(Cmd/Ctrl+F)으로 한글 단어 | 목차 이동·현재 항목 강조, 썸네일 현재 쪽 강조, 검색 결과 강조·순환 |
| C-3 | `annotations.pdf`: 하이라이트·밑줄·메모·펜·사각형·원 각 하나 추가, 색·두께·불투명도 변경, 삭제, 실행 취소·다시 실행 | 모두 즉시 반영. 메모 내용은 툴팁·대화상자. 저장 뒤 다시 열어도 같다 |
| C-4 | `simple.pdf` 에 텍스트 도구로 **한글 + 영문 문장** 추가(크기 10.5 pt 직접 입력, 색 변경), 이동·폭 조절, 두 번 클릭 재수정 | 번들 Noto Sans KR 로 그려진다. 재선택·재수정이 된다(#141) |
| C-5 | `text-lines-basic.pdf`·`text-lines-type3.pdf`: 텍스트 도구로 기존 줄 두 번 클릭 → 글 바꾸기 → 크기·색 바꾸기 → 줄 삭제 → 실행 취소 | 줄 밖은 그대로. Type3 줄은 대체 글꼴 안내. 자간 맞춤으로 폭이 비슷 |
| C-6 | 이미지 추가(PNG 투명·JPEG), 크기 조절·이동·삭제 | 투명 유지, JPEG 재압축 없음(파일 크기), 기존 이미지는 선택만 되고 이동 시 안내 |
| C-7 | `form-fields.pdf`: 텍스트·여러 줄·체크·라디오·콤보·목록 입력, Tab 이동, 한글 입력(IME) | 값이 저장되고 다시 열어도 유지. 서명 칸·읽기 전용은 안내만 |
| C-8 | 썸네일에서 쪽 회전·여러 쪽 선택 삭제·끌어서 이동·파일 끌어 놓기 삽입(암호 파일 `encrypted-aes256.pdf` 포함) | 즉시 반영, 암호 입력 창, 실행 취소로 복원 |
| C-9 | 병합(3개, 첫 파일 목차 유지)·분할(3쪽마다, 덮어쓰기 확인) | 결과 파일이 열리고 목차 유지, 분할 파일 수·쪽 수 맞음 |
| C-10 | 저장(Cmd/Ctrl+S), 다른 이름으로 저장, 읽기 전용 파일에 저장 시도, 저장 중 닫기 | 원본 교체는 임시 파일 뒤 교체. 읽기 전용은 "다른 이름으로 저장" 안내. 수정 표시(제목 `*`) |
| C-11 | 설정(일반·편집·고급) 바꾸고 재실행 | 기본 두께·색·크기·배율·사이드바·창 위치 복원. 언어 변경은 재시작 안내 |
| C-12 | `truncated.pdf`·`not_a_pdf.txt` 열기, `encrypted-aes256.pdf` 틀린 암호 → 맞는 암호 | 오류 안내 뒤 앱 정상. 암호 재질문 |
| C-14 | `redact-quote.pdf`: 리댁션 도구로 첫 줄 앞 단어 두 개를 끌어 표시, 빈 자리에 사각형 표시 하나 더 → 표시 클릭·Delete 로 하나 삭제 → 주석 > 리댁션 적용… (덮개 색 흰색으로) → 실행 취소 → 다시 실행 → 저장 → 다시 열기 | 표시는 붉은 테두리, 적용 뒤 그 자리가 흰 사각형이고 **검색·복사에서 지운 단어가 안 나온다**. 같은 줄 나머지 글자는 그대로. 실행 취소로 돌아온다. 저장 뒤 다시 열어도 지워져 있다(제목 `*` 사라짐) |
| C-15 | `redact-image.pdf`: 1쪽 이미지 둘(Im2·인라인)에 걸친 표시 → 적용(이미지 제거 켬) / 표시 남긴 채 다른 파일 열기 | 확인 창에 "이미지 2개" 와 공유 이미지 안내. 적용 뒤 1쪽 이미지 자리가 검정, 2쪽의 공유 이미지(Im1)는 그대로. 표시가 남은 채 열기는 "표시 버리기/취소" 상자 |
| C-16 | `text-lines-form.pdf` 3쪽(공유 Form 줄)에 표시 → 적용 / `signed-dummy.pdf` 에서 리댁션 도구 / 권한 암호 없이 연 제한 문서에서 리댁션 도구 | 확인 창의 "적용할 수 없는 표시" 목록에 사유, 적용 버튼 비활성. 서명 문서는 도구 비활성(상태 팁). 제한 문서는 권한 암호 입력 → 다시 열린 뒤 도구가 켜진다 |
| C-17 | `text-paragraphs.pdf`: 텍스트 도구로 영문 문단 둘째 줄 세 번 클릭(또는 편집 > 문단 선택) → Enter → 문장 추가 → 확인 / 한글 양쪽 맞춤 문단 글 고치기 / "첫째 둘째" 문단을 길게 고치기 / 크기 콤보 | 상태 표시줄 "문단 · N줄", 문단 폭 안에서 다시 줄바꿈되고 첫 줄 들여쓰기·굵은 낱말·행간이 남는다. 양쪽 맞춤 문단은 마지막 줄 말고는 오른쪽 끝이 맞는다. 아래 사각형과 겹치면 "그래도 넣기/취소" 상자. 복사한 글에 낱말 사이 공백이 하나. 실행 취소 한 번이면 원래대로 |
| C-18 | `text-paragraphs-flow.pdf`: 가운데 정렬 문단("the lazy dog when")·오른쪽 정렬 문단("and ends.")을 세 번 클릭 → Enter → 낱말 추가 / 왼쪽 문단 A 에 문장을 덧붙여 겹침 창에서 [아래 내용 내리기] / "Paragraph with a note" 를 길게 고치기 / 저장 뒤 Reader·Chrome·미리보기로 열기 | 상태 표시줄 "가운데 맞춤"·"오른쪽 맞춤", 줄마다 같은 정렬로 다시 나뉜다. 내리기면 Helvetica 두 줄·이미지·빨간 막대·Form 글이 함께 내려가고 오른쪽 단은 그대로, 실행 취소 한 번에 원래대로. 메모 문단은 내리기 단추가 꺼져 있고 이유가 보인다. 다른 뷰어에서도 같은 자리 |
| C-19 | `outline-edit.pdf` 사본: 목차 탭 [+] 로 2쪽에 책갈피 추가 → 이름 "새 절" → 끌어서 "Chapter 2" 아래로 → "1.1 Named destination" 이름을 한글로 바꾸기(F2) → "Link" 삭제(Delete) → Cmd/Ctrl+Z 로 하나씩 되돌리고 다시 실행 / 1쪽 삭제 후 실행 취소 / 저장 뒤 다시 열기. `signed-dummy.pdf`·`perm-no-assemble.pdf` 열기 | 편집마다 목차만 바뀌고 펼침·선택이 유지된다. 새 책갈피는 2쪽을 가리키고 쪽 삭제 뒤 1쪽, 취소하면 다시 2쪽. 다시 연 목차가 같다(이름 있는 목적지·GoTo 항목도 이동됨, 닫힌 장은 닫힌 채). 서명·권한 없는 문서는 [+]·[−] 가 꺼지고 툴팁에 이유 |
| C-20 | `deco-pages.pdf` 사본: 쪽 > 쪽 번호·머리말·워터마크… → 쪽 번호 "- {page} -" 아래 가운데, 머리말 왼쪽 "한글 제목", 꼬리말 오른쪽 "{page} / {pages}", 워터마크 "DRAFT" 45°·빨강 25% → 적용 → Cmd/Ctrl+Z → 다시 실행 → 다시 열어 형식 바꿔 적용 → [모두 지우기] / 범위 "9" 입력 / `perm-assemble-only.pdf` 메뉴 | 4쪽 모두 보이는 방향 기준 같은 자리(회전 쪽·가로 쪽·잘라낸 쪽 포함), 워터마크는 쪽 가운데 반투명. 꾸밈은 텍스트 상자로 골라지지 않는다. 실행 취소 한 번에 전부 빠지고 다시 열면 설정이 채워져 있다. 잘못된 범위는 칸이 빨갛고 [적용]이 꺼진다. 권한 없는 문서는 메뉴가 꺼지고 이유가 상태 표시줄에 |
| C-21 | `deco-pages.pdf` 사본: 쪽 > 쪽 번호·머리말·워터마크… → 워터마크 탭 [이미지 고르기…] 로 투명 PNG 로고 → 폭 50%·각도 20°·불투명도 30% → 적용 → 다시 열어 글 워터마크 "DRAFT" 만 더해 적용 → 범위 "1-2"·쪽 번호 `{page:roman}`·[이 쪽들만 바꾸기] 적용 → 범위 "3-4"·`{page}`·[이 쪽들만 바꾸기] 적용 → 저장 | 로고가 4쪽 모두 가운데에 반투명·20° 로 본문 위에(투명 부분은 비침). 두 번째 적용 뒤에도 로고가 그대로. 1~2쪽 "i"·"ii", 3~4쪽 "3"·"4". 3~4쪽에서 대화상자를 열면 그 쪽의 설정이 채워진다. 저장본이 Adobe Reader·Chrome·미리보기에서 같게 보인다 |
| C-13 | 앱을 강제 종료(작업 관리자/활동 상태 보기) → 재실행 | "지난번에 … 를 여는 중에 비정상 종료" 안내(다시 열기/열지 않기/보고 폴더/이슈). 보고 폴더에 기록 파일 |

## D. 인쇄 (실제 프린터)

| ID | 절차 | 기대 결과 |
|---|---|---|
| D-1 | `mixed-sizes.pdf` 인쇄 → 미리보기에서 **맞춤 / 실제 크기 / 큰 쪽만 축소** 를 바꿔 보며 각 모드로 1장씩 출력 | 출력물의 배치(여백·잘림·자동 회전)가 미리보기와 같다. A5·명함 쪽은 실제 크기에서 가운데, 큰 쪽은 축소 |
| D-2 | `print-flags.pdf` 인쇄 대화상자 열기 | 매수 2·쪽 범위 2쪽·양면이 미리 채워져 있고(/ViewerPreferences), 화면 전용 주석은 출력에 **없고** 인쇄 전용 주석은 **있다** |
| D-3 | `print-low-res.pdf` 와 `korean-embedded.pdf` 출력 | 저해상도(150dpi) 는 글자가 흐릿하지만 읽히고, 한글은 선명 |
| D-4 | `annotations.pdf` 흑백으로 출력 | 하이라이트가 회색으로 겹쳐 글자가 읽힌다 |
| D-5 | 인쇄 금지 문서(`perm-*` 중 인쇄 비트 없는 것을 만들거나 실제 문서)에서 Cmd/Ctrl+P | "권한 암호" 안내 → 소유자 암호 입력 → 인쇄 가능. 사용자 암호를 넣으면 "권한 암호가 아닙니다" |
| D-6 | `large-1000.pdf` 를 PDF 프린터로 전체 인쇄, 진행 중 다른 문서 열기 시도 | 진행 창(비모달), "인쇄 취소하고 열기 / 계속" 질문. 완료 뒤 PDF 1,000쪽 |

## E. 타 뷰어 표시 (저장본을 Adobe Reader·Chrome·Edge·미리보기에서)

**Poppler·macOS 미리보기 엔진(CoreGraphics·PDFKit) 판정은 CI 가 매 PR 에서 한다**(#173·#179 — 위 "자동으로 확인되는 것"). 여기서는 상용 뷰어 **Adobe Reader**·Firefox 의 화면, Reader 서명 패널처럼 자동화할 수 없는 것, 그리고 CI 러너와 다른 macOS 판(Intel Mac·macOS 13)의 미리보기만 본다. Chrome·Edge 는 PDFium 이라 OnPdf 와 같은 엔진이므로 한 번씩만 열어 본다.

**저장본 만들기**(두 플랫폼 중 한쪽에서 만들고 양쪽 뷰어로 본다): 아래 편집을 각각 한 파일에 하고 다른 이름으로 저장한다.

| 파일 | 편집 | 뷰어에서 볼 것 |
|---|---|---|
| E-1 `text-lines-basic.pdf` → `e1.pdf` | 기존 줄 두 개 수정(하나는 더 길게), 하나 삭제 | 고친 줄의 글꼴·굵기·위치가 OnPdf 와 같다. 지운 줄 자리가 비어 있다. 다른 줄·도형 변화 없음. **검색·복사**가 된다(글자 사이 공백이 끼지 않음, #79) |
| E-2 `simple.pdf` → `e2.pdf` | 한글+영문 텍스트 상자 2개 추가(번들 글꼴), 하나는 회전 쪽 | 한글이 깨지지 않고 같은 위치. 텍스트 선택·복사가 한글로 나온다(ToUnicode) |
| E-3 `annotations.pdf` → `e3.pdf` | 하이라이트·밑줄·메모(한글 내용)·펜·사각형(채움 50%)·원 추가, 기존 하이라이트 색 변경 | Adobe Reader 에서 **같은 모양·색·불투명도**, 메모는 아이콘 + 팝업 내용. 인쇄 플래그: Reader 의 인쇄 미리보기에 주석이 보인다 |
| E-4 `text-lines-type3.pdf` → `e4.pdf` | Type3 줄과 한글 줄을 수정 → 대체 글꼴 선택에서 **시스템 OTF(CFF) 글꼴**(macOS: Apple SD Gothic Neo·Noto Sans CJK OTF) 을 고른다 | 저장 때 "글꼴 변환" 후처리(`FontFile3/OpenType`). Adobe Reader·미리보기(CoreGraphics)에서 **글자가 보인다**(빈 네모·물음표면 실패 — CFF charset 문제) |
| E-5 `form-fields.pdf` → `e5.pdf` | 모든 칸 입력(한글 포함), 체크·라디오·콤보 | Adobe Reader 에서 값이 같고 한글 칸이 보인다(빈 서명 칸은 서명이 아니라 일반 저장 — 한글 칸은 임베딩 서브셋, #165. 저장본에 빈 서명 칸이 남아 Reader 에서 서명할 수 있다). Chrome·Edge 에서도 값 표시 |
| E-5b `form-appearance.pdf` → `e5b.pdf` | 모든 텍스트 칸·콤보(서울특별시)에 한글 입력(가운데·오른쪽·자동 크기·콤·여러 줄·회전 칸 포함) → 저장 | **Firefox(pdf.js)**·Chrome·Edge·Adobe Reader·미리보기·휴대폰에서 한글이 OnPdf 와 같은 위치·정렬로 보인다(임베딩 서브셋, #163). 비밀번호 칸은 `*`. `pdffonts e5b.pdf`(있으면) 에 emb=yes 인 `…+NotoSansKR` 하나 |
| E-6 `bookmarks.pdf` → `e6.pdf` | 2쪽 회전, 5쪽 삭제, `simple.pdf` 끝에 삽입, 3쪽을 맨 앞으로 이동 | 쪽 순서·회전이 같고 목차가 살아 있다(지운 쪽 항목은 비활성) |
| E-7 `scanned.pdf` → `e7.pdf` | PNG(투명)·JPEG 이미지 추가, 크기 조절 | 투명 영역이 아래 스캔 이미지를 비친다. JPEG 화질 그대로 |
| E-8 `signed-dummy.pdf` → `e8.pdf` | 하이라이트 하나 추가 → 저장 | Adobe Reader 서명 패널: "문서가 서명 뒤 수정됨" 이되 **서명이 깨지지 않음**(증분 저장). 원본 바이트가 앞부분에 그대로(`cmp -n <원본 크기>`) |
| E-9 `simple.pdf` → `e9.pdf`, `e9-ko.pdf` | 문서 보안: 열기 암호 `open-pw`·권한 암호 `owner-pw`·복사 끔·인쇄 저품질 → 저장. 같은 설정에 열기 암호만 `한글암호` 로 → `e9-ko.pdf` | Adobe Reader 가 두 파일 모두 열기 암호로 열리고(한글 암호 포함), 문서 속성 > 보안이 AES-256·복사 안 됨·저해상도 인쇄. 권한 암호로 열면 제한 없음. (macOS 미리보기에서 `e9-ko.pdf` 가 안 열리는 것은 알려진 한계 — 대화상자 경고가 떴는지만 본다) |
| E-10 `redact-quote.pdf`·`redact-image.pdf` → `e10.pdf`, `e10-img.pdf` | 첫 줄 가운데 단어(`spaced words`)·한글 줄 일부·Type3 `AB` 에 표시 → 리댁션 적용(검정) → 저장. 이미지 파일은 Im2·인라인 이미지에 표시 → 적용 → 저장 | Adobe Reader·Chrome·Edge·미리보기에서 지운 자리가 검은 사각형이고 **같은 줄의 남은 글자 위치가 OnPdf 와 같다**(TJ 보정 — 밀리면 실패). Reader 의 찾기(Ctrl+F)로 지운 단어가 안 나오고, 복사해 붙여도 없다. Reader 문서 속성 > 글꼴에 변화 없음. 이미지 파일은 2쪽의 공유 이미지가 그대로. `qpdf --check` 오류 0 |
| E-11 `text-paragraphs.pdf` → `e11.pdf` | 영문 문단에 문장 추가, 한글 양쪽 맞춤 문단 고치기 → 저장 | Adobe Reader·Chrome·Edge·미리보기에서 OnPdf 와 같은 줄 나눔·양쪽 맞춤. 찾기·복사로 고친 문장이 낱말 사이 공백 하나로 나온다. `qpdf --check` 오류 0 |
| E-12 `outline-edit.pdf` → `e12.pdf` | 첫 장 이름을 "바뀐 첫 장 😀" 로, 그 아래 새 책갈피(4쪽), "Link" 를 맨 앞으로 → 저장 | Adobe Reader·Chrome·Edge·미리보기의 책갈피 창이 OnPdf 와 같은 트리·제목(한글·이모지 깨짐 없음)이고 클릭하면 같은 쪽으로 간다. "1.1 Named destination"(이름 있는 목적지)·"1.2 GoTo action" 도 이동. 첫 장은 빨간 굵은 글씨 그대로(색·굵게를 표시하는 뷰어에서). `qpdf --check` 오류 0 |
| E-13 `deco-pages.pdf` → `e13.pdf` | C-20 의 꾸밈을 적용 → 저장 | Adobe Reader·Chrome·Edge·미리보기에서 OnPdf 와 같은 자리·크기, 워터마크가 같은 투명도로 본문 위에. 쪽 번호·머리말을 찾기·복사할 수 있다(한글 포함). `qpdf --check` 오류 0 |
| E-8b `signature-ur3.pdf`·`signature-nested.pdf` → `e8b-*.pdf` | 각각 하이라이트 하나 → 저장 | 원본 바이트가 앞부분에 그대로(증분 저장 — Reader 확장 기능·중첩 서명 보존, #165). 쪽 편집 때 서명 경고가 뜬다 |

각 저장본은 `qpdf --check e*.pdf`(또는 `onpdf_cli check`) 가 오류 0 이어야 한다.

## F. 언어

| ID | 절차 | 기대 결과 |
|---|---|---|
| F-1 | 시스템 언어 한국어 → 앱 | 메뉴·툴바·대화상자·상태 표시줄·설정 전부 한국어. Qt 표준 버튼(예/아니요/취소, 파일 대화상자)도 한국어 |
| F-2 | 시스템 언어 영어 → 앱 | 전부 영어(원문). 복수형이 1/2 에서 올바름 — 인쇄 미리보기 "1 sheet"/"2 sheets", 분할 덮어쓰기 확인 "1 file"/"2 files" |
| F-3 | 설정 > 일반 > 언어를 반대로 바꾸기 → 재시작 안내 → 재실행 | 바뀐 언어로 뜬다. `--lang ko|en` 인수가 설정보다 우선 |
| F-4 | 한국어 UI 에서 긴 문구가 잘리는 곳 찾기(설정 대화상자·인쇄 미리보기·충돌 안내) | 잘림·겹침 없음(있으면 스크린샷과 함께 이슈) |

## G. 악성·극단 입력

| ID | 절차 | 기대 결과 |
|---|---|---|
| G-1 | `pattern-bomb.pdf` 열기 → 2~4쪽으로 | 열 때 비모달 안내 1회, 2~4쪽은 "이 쪽은 표시할 수 없습니다", 썸네일 "표시 불가", 그 쪽에서 도구 비활성. 앱 응답 유지 |
| G-2 | `jpx_numcomps.pdf` 열기(B-4 와 같음, Windows 에서도) | 앱 생존, 그 쪽만 거부, 보고 폴더에 자식 크래시 기록 2개 |
| G-3 | 설정 > 고급에서 "별도 프로세스" 끄기 → 다음 문서부터 `pattern-bomb.pdf` | 사전 검사로 여전히 거부(자식 없이도 안전). JPX 파일은 이 모드에서 앱이 종료될 수 있다 — **의도된 한계**, 다음 실행 때 충돌 안내가 뜨는지 확인 |
| G-4 | `large-1000.pdf` 를 열어 둔 채 메모리 사용 확인(활동 상태 보기/작업 관리자), 10분 스크롤·확대 | 타일 캐시 상한(설정값, 기본 256MB) 근처에서 안정. 자식 프로세스 메모리도 폭주하지 않는다 |
| G-5 | 탐색기·Finder 에서 한글·공백·이모지 폴더의 PDF 를 **두 번 클릭·끌어 놓기**로 열기 (열기·저장·분할 자체는 자동 테스트) | 열린다(파일 연결·끌어 놓기 경로 전달) |

## 기록

아래 표를 복사해 `qa-results/<버전>-<날짜>.md`(저장소 밖 또는 이슈 #117 댓글)에 채우고, 판별 요약은 아래 "진행 기록" 에 한 절로 남긴다(실기기·뷰어 판, 결과, 발견 이슈 — 상세 메모·스크린샷은 저장소 밖). 결과는 `통과` / `실패(#이슈)` / `해당 없음` / `보류(사유)` / `생략(사유)`.

| ID | Windows 10 | Windows 11 | macOS 13 Intel | macOS Apple Silicon | 비고 |
|---|---|---|---|---|---|
| A-1 … A-9 | | | — | — | |
| B-1 … B-7 | — | — | | | |
| C-1 … C-18 | | | | | |
| D-1 … D-6 | | | | | 프린터 모델: |
| E-1 … E-13 | Reader / Chrome / Edge | | 미리보기 / Reader / Chrome | | |
| F-1 … F-4 | | | | | |
| G-1 … G-5 | | | | | |

### 진행 기록

#### 0.19.0 — 2026-12-13, macOS 13.7.8 Intel (x86_64) 실기기 2차 (#285)

앱은 **GitHub Release `v0.19.0` 의 `OnPdf-0.19.0-macos-x64.dmg`**(체크섬 일치, ad-hoc 서명·미공증)에서 꺼낸 것. 지난 2026-12-11 기록(#274)에 이어 같은 기기에서 **화면이 뜨는 항목**을 진행했다 — 확인은 앱의 `--screenshot`(창을 PNG 로 저장, 임시 설정·임시 보고 폴더라 사용자 설정 불변) + 프로세스 관찰. 화면 기록·손쉬운 사용 권한이 없어 마우스·키보드 조작 항목은 보류.

| ID | macOS 13 Intel | 비고 |
|---|---|---|
| B-2 | 통과 | 창 렌더 확인: `simple.pdf`(도형·2쪽 가로·썸네일), `korean-embedded.pdf`(한글 CID 선명). UI 한국어·다크 모드. `--self-test`(한글 경로) `ok: OnPdf 0.19.0` 재확인 |
| B-4 | 통과 | `open` 실행에서 프로세스 둘(부모 + `--render-child`). `jpx_numcomps.pdf`(pdf.js, #125): 앱 생존, 그 쪽만 "이 쪽은 표시할 수 없습니다", 상태 표시줄 "1쪽을 표시할 수 없습니다: page 1: render process crashed (2x)" — 자식 재시작 2회 뒤 거부 설계대로 |
| B-5 | 통과 | 각 실행 종료 뒤 `--render-child` 잔여 프로세스 0 |
| B-6 | 보류 | 외장 모니터 없음 + 화면 조작 권한 없음 |
| B-7 | 생략 | 시스템 언어 변경 대신 `--lang en` 으로 영어 UI 확인(F 참조) |
| C-1 (일부) | 통과 | `large-1000.pdf`: 창 생성 + 첫 쪽 렌더 + PNG 저장까지 프로세스 전체 1.33초, 최대 메모리 138MB, 썸네일 로드. 스크롤·확대는 보류(조작 권한) |
| C-12 (일부) | 통과 | `truncated.pdf` → "invalid PDF format" 안전 오류(크래시 없음). 암호 재질문은 보류(모달 조작) |
| F-1 (일부) | 통과 | 시스템 한국어에서 메뉴 탭·상태 표시줄 한국어("목차"·"쪽"·"캐시"·"타일") |
| F-2 (일부) | 통과 | `--lang en` 으로 영어 UI("Contents"·"cache"·"tile"). 복수형 문구(인쇄 미리보기)는 보류 |
| G-1 | 통과 | `pattern-bomb.pdf`: 1쪽 정상 렌더, 2쪽 "표시할 수 없습니다" + 상태 표시줄 "tiling pattern needs about 4.85e+11 tiles per page (XStep 0.001, YStep 0.001)" — 사전 검사 거부. 비모달 안내는 `--screenshot` 모드가 억제해 보류 |
| G-2 | 통과 | B-4 와 같음. 보고 폴더 기록 확인은 보류(`--screenshot` 은 임시 보고 폴더) |
| G-5 (근사) | 통과 | `한글 폴더 😀/한글 파일명 😀.pdf` 경로 전달로 열림·렌더 정상. Finder 두 번 클릭은 보류 |
| E (미리보기, macOS 13) | 통과(자동 비교) | 이 기기의 PDFKit(13.7.8)으로 `onpdf_compat_tests` CoreGraphics 전 항목 비교 — 렌더 비교 전부 통과, `AddedKoreanText` 추출만 PDFKit 13.7 특성(첫 글자 줄 분리, 렌더는 통과)으로 실패. Adobe Reader·Chrome 화면 확인은 보류(미설치/조작 권한) |

남은 것(이 기기): 화면 조작 항목(C 대부분·D·E 상용 뷰어 화면·F-4·G-4) — 화면 기록·손쉬운 사용 권한을 주면 이어서. 서명·공증 빌드가 나오면 B-1·B-3·B-4(hardened runtime 자기 재실행) 재확인.

#### 0.19.0 — 2026-12-11, macOS 13.7.8 Intel (x86_64) (#274)

앱은 **GitHub Release `v0.19.0` 의 `OnPdf-0.19.0-macos-x64.dmg`**(배포물 그대로, ad-hoc 서명·미공증)를 읽기 전용으로 마운트해 꺼낸 것. `/Applications` 에는 설치하지 않았다(개발 빌드와 겹치지 않게). 처음으로 **Intel·macOS 13 기기**에서 x64 DMG 를 점검했다 — v1.0 게이트(#117)의 "Intel Mac·macOS 13 기기(DMG)" 대상 기기.

| ID | macOS 13 Intel | 비고 |
|---|---|---|
| B-1 (일부) | 통과 | `SHA256SUMS.txt` 와 체크섬 일치(`d18e120b…86f3`). DMG 안 `OnPdf.app`·Applications 바로가기·README, `CFBundleShortVersionString` 0.19.0, `LSMinimumSystemVersion` 13.0, 실행 파일 x86_64·minos 13.0, `codesign --verify --deep --strict` 통과. `--self-test`(한글 경로 + `한글 파일명.pdf`) `ok: OnPdf 0.19.0`. 배포 바이너리에 0.19.0 신기능이 들어 있다(`{page:roman}` 자리표시, 이미지 워터마크 UI 식별자 `page_decorations_image_pick`·`_only_targets`·`_image_opacity`) |
| B-3 | 보류(미공증) | `spctl` 거절 — 서명·공증 빌드가 아니라 예상한 결과(#117) |
| C(화면 조작) | 보류 | 화면 조작 항목은 이번에도 하지 않았다. 같은 동작(이미지 워터마크·로마 숫자 꾸밈)은 세 플랫폼 CI 앱 테스트가 확인한다 |

#### 0.18.0 — 2026-12-10, macOS 26.7.3 Apple Silicon

앱은 **GitHub Release `v0.18.0` 의 `OnPdf-0.18.0-macos-arm64.dmg`**(배포물 그대로, ad-hoc 서명·미공증)를 읽기 전용으로 마운트해 꺼낸 것. `/Applications` 에는 설치하지 않았다(개발 빌드와 겹치지 않게).

| ID | macOS Apple Silicon | 비고 |
|---|---|---|
| B-1 (일부) | 통과 | `SHA256SUMS.txt` 와 체크섬 일치(`51efc608…ed67`). DMG 안 `OnPdf.app`·Applications 바로가기·README, `CFBundleShortVersionString` 0.18.0, `LSMinimumSystemVersion` 13.0, 실행 파일 minos 13.0, `codesign --verify --deep --strict` 통과. `--self-test`(한글 경로) `ok: OnPdf 0.18.0`. 쪽 > 쪽 번호·머리말·워터마크… 메뉴가 있다 |
| B-3 | 보류(미공증) | `spctl` 거절 — 서명·공증 빌드가 아니라 예상한 결과(#117) |
| C-18 · C-19 · C-20 | 보류 | 화면 조작으로 하려 했으나 사용자가 다른 앱을 쓰는 중이라 중단 — 다음 판에서. 같은 동작은 세 플랫폼 CI 앱 테스트(문단·목차·쪽 꾸밈)가 확인한다 |
| E-11 · E-12 · E-13 | 보류 | 저장본은 compat 테스트로 만들었고 Poppler·CoreGraphics 자동 비교는 통과. Reader·Chrome·Edge 화면 확인은 사용자 몫(Chrome 내장 뷰어는 브라우저 자동화로 화면을 잡을 수 없다) |

#### 0.14.0 — 2026-12-05, macOS 26.7.3 Apple Silicon (#246)

환경: 다크 모드·한국어 UI. 앱은 **GitHub Release `v0.14.0` 의 `OnPdf-0.14.0-macos-arm64.dmg`**(배포물 그대로, ad-hoc 서명·미공증). 조작은 System Events·cliclick 자동화, 입력 직전마다 맨 앞 앱을 확인했다.

| ID | macOS Apple Silicon | 비고 |
|---|---|---|
| B-1 (일부) | 통과 | `SHA256SUMS.txt` 와 체크섬 일치. DMG 안 `OnPdf.app`·Applications 바로가기·README, `CFBundleShortVersionString` 0.14.0, `LSMinimumSystemVersion` 13.0, `codesign --verify --deep --strict` 통과. `/Applications` 로 복사해 실행. `--self-test`(한글 경로) `ok: OnPdf 0.14.0`, 사용자 설정 불변 |
| B-3 | 보류(미공증) | `spctl` 거절 — 서명·공증 빌드가 아니라 예상한 결과(#117) |
| C-5 (서식 구간) | 통과 | `text-lines-runs.pdf`(#239·#242): 굵게+보통 줄 선택 시 상태 표시줄 "서식 구간 2개", 끝 글자 지우기 → 확인 창 없이 적용·구간 사이 간격 유지. 12+16pt 줄을 크기 18 → 18·24pt(같은 비율)·기준선 유지. 자간 0.8·1.5 Tc 줄 수정 → 구간별 자간 유지. Cmd+S 저장본: qpdf 경고 0, 추출 문장 그대로, `pdffonts` 에 보통·굵게 두 글꼴(임베딩·서브셋·ToUnicode), 종료 때 저장 질문 없음 |

#### 0.13.0 — 2026-12-04, macOS 26.6 Apple Silicon (#230)

환경: 다크 모드·한국어 UI. 앱은 `v0.13.0` 과 같은 소스(develop 8b38e08)의 로컬 릴리스 빌드(ad-hoc 서명, `/Applications`) — **배포 DMG·서명·공증 빌드가 아니다**(A·B 절은 서명 빌드에서). C-14~16 은 리댁션 머지 직후 dev-app 빌드(develop ea4927e)에서 했다. 조작은 System Events·cliclick 자동화, 입력 직전마다 맨 앞 앱을 확인했다.

| ID | macOS Apple Silicon | 비고 |
|---|---|---|
| C-3 (일부) | 통과 | 펜 끌어 옮기기(점선 미리보기)·Shift+→ 3회가 실행 취소 한 번에 돌아옴(#217), 같은 줄 취소선 세 개가 같은 높이(#215). 한글 경로 저장본: qpdf 오류 0, StrikeOut 3·Ink 1 모두 AP, 미리보기 엔진도 옮긴 자리에 그림 |
| C-13 (관련) | 통과 | `--self-test` 뒤 일반 실행에 충돌 안내 없음, 종료 뒤 세션 표식 없음(#213) |
| C-14 | 통과 | 표시 추가·선택·Delete, 적용 창(표시 1·글자 13·이미지 0, 흰 덮개), 찾기·복사에 지운 단어 없음, 실행 취소·다시 실행, 저장 뒤 다시 열어도 유지. 0.13.0 에서 `spaced words` + 한글 일부(표시 2·글자 15)로 다시 확인 |
| C-15 | 통과 | 이미지 2개 제거, 2쪽 공유 이미지 유지, 표시 남긴 채 열기 → 표시 버리기/취소, 저장 질문을 취소하면 표시 유지 |
| C-16 | 통과 | 공유 Form 줄은 사유와 함께 적용 비활성, 서명 문서는 도구 비활성, 제한 문서는 권한 암호로 다시 열린 뒤 적용·암호화 유지. 같은 쪽의 무관한 표시까지 건너뛰던 문제는 #211 로 고침 |
| D-1 … D-6 | 생략(사용자 결정) | 실제 프린터 출력은 이번 판에서 하지 않음. 한 턴 한 장 인쇄(#225)는 세 플랫폼 CI 앱 테스트로 확인 |
| E-10 Reader | 통과 | Adobe Acrobat Reader 26.003.22110: 열기 경고 없음, 덮개·남은 글자 위치가 OnPdf 와 같음, 찾기에서 `spaced`·`words`·`second`·`텍스트`·`between` 없음(`this`·`Quote`·`한글`·`images` 는 찾음), 글꼴 목록 원본과 같음, 닫을 때 저장 질문 없음(파일 해시 불변), 2쪽 공유 이미지 유지. 복사 대신 "텍스트로 저장" 추출로 지운 글자 없음 확인 |
| E-10 미리보기·Poppler | 통과 | 표시 동일, PDFKit·`pdftotext` 추출에 지운 글자 없음, `qpdf --check` 오류 0 |
| E-10 Chrome | 통과 | Chrome(macOS): `e10.pdf`·`e10-img.pdf` 화면이 OnPdf 와 같음 — 덮개·남은 글자 위치, 1쪽 체크 무늬·Form 이미지 유지, 2쪽 공유 이미지 유지. 찾기는 하지 않음(엔진이 OnPdf 와 같은 PDFium — C-14 의 찾기 결과와 같다) (#232) |
| E-10 Edge | 보류 | 미설치 |
| E-1 Reader | 통과 | `text-lines-basic`·`text-lines-kern` 줄 수정·삭제: 화면이 OnPdf 와 같고 "텍스트로 저장" 추출에 고친 줄이 나오고 지운 줄은 없음, 자간 넓힌 줄도 글자 사이 공백 없이 나옴 (#234) |
| E-2 Reader | 통과 | 한글 텍스트 상자(2쪽): 표시·추출 정상 |
| E-3 Reader | 통과 | 주석 6종이 주석 목록에 6개, 한글 메모 내용 보임, 모양·색·불투명도가 OnPdf 와 같음 |
| E-4 Reader | 통과 | CFF(OTF) 대체 글꼴 줄 "Hello 한글 CID" 가 보이고 추출됨 |
| E-5b Reader | 통과(참고) | 한글 값이 임베딩 글꼴로 OnPdf 와 같은 자리. **콤보 칸만** Reader 가 /DA(Helvetica)로 다시 그려 값이 칸 아래로 조금 잘린다 — 저장본 AP 는 정상이고 /DA 를 바꾸지 않는 결정의 결과 |
| E-5 | 하지 않음 | `form-fields.pdf` 저장본은 만들지 않음(폼 표시는 E-5b 가 다룸) |
| E-6 Reader | 통과 | 쪽 순서(3·1·2·4…)·삽입 쪽, 목차(책갈피) 유지 |
| E-7 Reader | 통과 | 투명 PNG·JPEG 모양이 OnPdf 와 같음 |
| E-8·E-8b Reader | 통과 | OnPdf 앱에서 형광펜 → Cmd+S: 서명 경고 → "서명 보존을 위해 증분 저장", 세 파일 모두 원본 바이트가 앞부분에 그대로. Reader 가 "수정 버전 1" 서명으로 인식, 형광펜 표시. 픽스처 서명이 가짜라 원본도 "잘못된 서명" — 서명 유효성 유지는 실제 서명 문서로 다시 볼 것 |
| E-9 Reader | 통과 | 열기 암호 없이 안 열림, `open-pw` 로 열림. 보안 세부: 256비트 AES, 인쇄 저해상도(150dpi), 내용 복사 안 됨(복사 금지라 "텍스트로 저장" 도 막힘) |
| E-9b Reader | 통과 | 한글 열기 암호로 열리고 한글 표시 정상. **macOS 암호 칸은 한글 입력기가 꺼져** 한글 암호는 붙여넣기로만 넣을 수 있다(Reader 공통 — 앱 경고 문구에 넣을지 검토) |
| 편집 깜박임 | 통과 | 352쪽 문서에 사각형 추가 화면 녹화 83프레임 중 흰 프레임 0(#219) — 체크리스트 밖 항목 |

남은 것: Windows 10/11 전부(A·C·F·G), Intel Mac·macOS 13(B-2), 서명·공증 빌드(A-8·B-1·B-3), 실제 프린터(D), Edge(E), E-5(`form-fields`) Reader, 실제 서명 문서의 E-8, F·G 절.

실패는 `bug` 라벨 이슈로 올린다 — 제목 접두 `QA:`, 본문에 체크리스트 ID·배포물 파일 이름·OS 판·재현 파일(저장소 파일이면 이름, 실제 문서면 특징만)·스크린샷. 앱 충돌이면 보고 폴더의 `crash-*.txt`(와 Windows `.dmp`)를 붙인다 — 파일 경로는 기록에 들어가지 않는다.

## 관련 문서
- 서명·공증 설정과 검증 명령: [signing.md](signing.md)
- 렌더 자식 프로세스의 장애 처리 표: [render-process.md](render-process.md)
- 배포 안내문(사용자가 보는 것): `packaging/README-windows.txt`, `packaging/README-macos.txt`
