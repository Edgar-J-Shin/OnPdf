#pragma once

// qpdf 기반 구조 작업(병합·쪽 추출·검사). qpdf 헤더는 qpdf_tools.cpp 안에서만 포함한다.
// PDFium 과 무관하므로 어느 스레드에서든 부를 수 있다 (한 번에 하나씩 — 호출자가 직렬화).
// 출력은 호출자가 write_files_safely 의 임시 파일을 넘겨 "임시 → 검증 → 교체" 를 지킨다

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/compress_plan.h"
#include "onpdf/core/engine/document_security.h"
#include "onpdf/core/engine/form_appearance.h"
#include "onpdf/core/engine/object_map.h"
#include "onpdf/core/engine/outline_edit.h"
#include "onpdf/core/engine/qpdf_health.h"
#include "onpdf/core/engine/render_hazard.h"
#include "onpdf/core/error.h"
#include "onpdf/core/page_ranges.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace onpdf::engine {

struct StructureInput {
  std::filesystem::path path;
  std::string password;  // UTF-8. 비면 없음
};

// 병합·분할 결과의 보안 (#195): 평문 / 원본 파일의 암호화 그대로 / 새 보안(AES-256 R6)
struct OutputSecurity {
  enum class Kind { kPlain, kCopy, kSet };
  Kind kind = Kind::kPlain;
  std::filesystem::path copy_from;  // kCopy: 이 파일의 암호화를 복사 (평문 파일이면 결과도 평문)
  std::string copy_password;        // kCopy: copy_from 을 여는 암호 — 결과도 이 암호로 열린다
  DocumentSecurity security;        // kSet (두 암호가 비면 평문과 같다)

  static OutputSecurity plain() { return {}; }
  static OutputSecurity copy(std::filesystem::path from, std::string password) {
    OutputSecurity s;
    s.kind = Kind::kCopy;
    s.copy_from = std::move(from);
    s.copy_password = std::move(password);
    return s;
  }
  static OutputSecurity set(DocumentSecurity security) {
    OutputSecurity s;
    s.kind = Kind::kSet;
    s.security = std::move(security);
    return s;
  }
  // 결과 파일을 여는 암호 (검증·다시 열기)
  [[nodiscard]] std::string reopen_password() const {
    if (kind == Kind::kCopy) return copy_password;
    if (kind == Kind::kSet) return security.reopen_password();
    return {};
  }
};

// 암호화 여부와 입력 암호가 소유자(권한) 키에 맞았는지 (#195)
struct PasswordAccess {
  bool encrypted = false;
  bool owner = true;  // 평문이면 참
};

struct JobReport {
  std::vector<std::string> warnings;  // qpdf 경고 (손상 복구 등). 비어 있지 않아도 성공이다
  int converted_fonts = 0;            // rewrite 가 CFF 규격으로 바꾼 글꼴 수 (#73)
  int form_appearances = 0;           // rewrite 가 임베딩 글꼴로 다시 그린 폼 위젯 수 (#163)
  bool security_applied = false;      // rewrite 가 RewriteOptions::security 를 적용했다 (#181)
  int outline_items = -1;             // rewrite 가 다시 쓴 목차 항목 수 (#256), -1 = 하지 않음
  int reply_links = -1;               // rewrite 가 /IRT 를 쓴 답글 수 (#389), -1 = 하지 않음
  int line_annots = -1;               // rewrite 가 /Line·/PolyLine 키를 쓴 주석 수 (#391), -1 = 하지 않음
  int stamp_names = -1;               // rewrite 가 /Name 을 쓴 도장 수 (#392, 최선 노력), -1 = 하지 않음
  std::optional<CompressReport> compress;  // RewriteOptions::compress 의 그림 단계 보고 (#473)
};

// 용량 줄이기의 그림 단계 (#473, RewriteOptions::compress). params.threshold_dpi == 0 이면 그림을
// 건드리지 않는다(무손실 — 객체 스트림 생성·Flate 재압축만). should_cancel 은 그림 사이에, progress
// (10..85) 는 그림마다 작업 스레드에서 불린다
struct ImagePass {
  CompressLevelParams params;
  std::function<bool()> should_cancel;
  std::function<void(int percent)> progress;
};

// 도장 저장 계획 한 항목 (#392): 쪽 page 의 /NM nm 인 /Subtype /Stamp 주석에 /Name /<name> 을 쓴다.
// PDFium 공개 API 로는 이름 값을 못 쓴다. 최선 노력 — 없는 NM 은 건너뛴다(저장 실패가 아니다)
struct StampPlanEntry {
  int page = 0;
  std::string nm;
  std::string name;  // "Approved"·"Draft"… (앞 '/' 없이)
  friend bool operator==(const StampPlanEntry&, const StampPlanEntry&) = default;
};

// 선 주석 저장 계획 한 항목 (#391): 쪽 page 의 /NM nm 주석(메모리에서는 /Square 운반체)을
// /Subtype /Line(또는 /PolyLine) 으로 바꾸고 /L(또는 /Vertices)·/LE·/BS << /W /S /D >>·/IC 를 쓴다.
// /Border 는 지운다. 좌표는 사용자 좌표(x0 y0 x1 y1 …), 끝 모양은 PDF 이름("None"·"OpenArrow"…)
struct LinePlanEntry {
  int page = 0;
  std::string nm;
  bool polyline = false;
  std::vector<double> points;
  std::string le_start = "None", le_end = "None";
  double width = 1.0;
  std::vector<double> dash;       // 비면 /S /S
  std::optional<Color> interior;  // 없으면 /IC 를 지운다
  friend bool operator==(const LinePlanEntry&, const LinePlanEntry&) = default;
};

// 답글 연결 (#389): 쪽 page 의 /NM reply_nm 주석에 /IRT = 같은 쪽의 /NM parent_nm 주석, /RT /R 을
// 쓴다. PDFium 공개 API 로는 간접 참조·이름 값을 못 써서 저장 재작성이 맡는다
struct ReplyLink {
  int page = 0;
  std::string reply_nm;
  std::string parent_nm;
  friend bool operator==(const ReplyLink&, const ReplyLink&) = default;
};

// rewrite 옵션 (#73): OnPdf 가 FPDFText_LoadCidType2Font 로 넣은 OTF(CFF) 서브셋은 /FontFile2 안의
// CFF 라 규격 위반이다. FontFile2 바이트의 FNV-1a 64 hex(= 엔진의 서브셋 key)가 convert_cff_keys 에
// 있으면 FontFile3/OpenType + CIDFontType0
// + charset 항등으로 바꾼다. 비어 있으면 재작성만 한다
// form_fields·form_builder (#163): 이 이름의 텍스트 칸·콤보 위젯 가운데 AP 가 비임베딩 Type0 글꼴을
// 쓰는 것(PDFium 의 CJK 대체)의 `/Tx BMC … EMC` 본문을 빌더가 만든 임베딩 서브셋 본문으로 바꾼다.
// 빌더 오류·대상 없음이면 그 부분만 건너뛴다(재작성은 계속)
struct RewriteOptions {
  std::vector<std::string> convert_cff_keys;
  std::vector<std::string> form_fields;
  const FormAppearanceBuilder* form_builder = nullptr;  // 비소유 — 호출 동안만
  // 출력 보안 (#181): 비면 입력의 암호화 유지. 있으면 입력을 password 로 풀고 이 설정으로 쓴다 —
  // 두 암호가 비면 평문, 아니면 AES-256(R6)·메타데이터 암호화
  std::optional<DocumentSecurity> security;
  // 목차 재작성 (#256): 저장본의 /Outlines 를 PDFium 과 같은 전위 순회로 읽어 원본 제목 목록과
  // 대조한 뒤(다르면 실패) 계획대로 다시 엮는다. 원본 항목 사전은 링크 키(/Parent /First /Last
  // /Next /Prev /Count)만 바꾸고 나머지(대상·액션·색·굵게·알 수 없는 키)는 그대로. 새 항목은 /Title
  // /Dest [쪽 /XYZ left top null]. 계획이 비면 /Outlines 를 지운다
  std::optional<OutlinePlan> outline;
  // 답글 연결 (#389): 각 항목의 쪽에서 /NM 으로 답글·부모 주석을 찾아 답글에 /IRT(부모 간접 참조)·
  // /RT /R 을 쓴다. 직접 사전인 주석은 먼저 간접 객체로 바꾼다. 둘 중 하나라도 없으면 실패(안전
  // 쪽). 빈 목록은 "쓸 것 없음" — 객체 모델 경로만 탄다
  std::optional<std::vector<ReplyLink>> replies;
  // 선 주석 (#391): 답글과 같은 규칙 — 쪽에서 /NM 으로 찾아(직접 사전은 간접화) 키를 쓴다. 없는 NM
  // 은 실패(안전 쪽). 빈 목록은 "쓸 것 없음"
  std::optional<std::vector<LinePlanEntry>> lines;
  // 도장 /Name (#392): 쪽에서 /NM 으로 찾아 /Name 을 쓴다. 없는 NM·Stamp 아님은 건너뛴다(최선 노력).
  // 빈 목록은 "쓸 것 없음"
  std::optional<std::vector<StampPlanEntry>> stamps;
  // 복구 저장 (#281): 다른 옵션이 모두 비어도 객체 모델 경로로 간다 — 비ASCII 암호의 PDFDoc
  // 재시도(#264)와 경고 수집이 그 경로에만 있다. security 가 없으면 입력의 암호화를 유지한다
  bool repair = false;
  // 용량 줄이기 (#473): 있으면 객체 모델 경로로 그림을 다시 부호화하고(ImagePass), 객체 스트림을
  // 새로 만들며(qpdf_o_generate) Flate 스트림을 다시 압축한다. 압축 수준은 qpdf 기본 —
  // Pl_Flate::setCompressionLevel 은 프로세스 전역이라 다른 스레드의 저장 재작성과 경쟁한다.
  // 손실 단계는 암호 문서를 소유자가 아니면서 수정 권한 없이 열었으면 kPermissionDenied. 취소면
  // kCancelled (출력 미완성 — 호출자의 임시 파일)
  std::optional<ImagePass> compress;
};

// 그림 XObject 한 장 (#473, 테스트·진단용). SMask 로 쓰이는 그림은 본 그림의 smask_* 로만 나온다
struct ImageCensusEntry {
  std::string name;  // /Name (앞 '/' 없이), 없으면 빈 값
  int width = 0, height = 0, bits = 0;
  std::string color_space;  // 이름 또는 배열의 첫 이름 (앞 '/' 없이)
  std::string filter;       // 첫 필터 이름 (앞 '/' 없이), 없으면 빈 값
  std::uintmax_t raw_bytes = 0;
  bool adobe_marker = false;  // DCT 머리의 APP14 "Adobe"
  bool has_smask = false;
  int smask_width = 0, smask_height = 0, smask_bits = 0;
  std::string smask_filter;
  std::string decoded_hash;  // 해독한 표본의 FNV-1a 64 hex (해독 실패면 빈 값)
};

// 글꼴 통계 (테스트·검증용)
struct FontCensus {
  int cid_type2 = 0;
  int cid_type0 = 0;
  int fontfile2_otto = 0;  // /FontFile2 에 CFF(OTTO) — 규격 위반
  int fontfile3_opentype = 0;
  int cid_to_gid_maps = 0;
  bool charsets_identity = true;  // FontFile3/OpenType 의 CID-keyed CFF charset 이 모두 항등
  // 복합 글꼴(Type0·CIDFont)의 /BaseFont 와 그 FontDescriptor 의 /FontName (선두 '/' 제외, #175)
  std::vector<std::string> names;
};

// 서명 판정 (#165): 빈 서명 칸(/V 없음)은 서명이 아니다. PDFium FPDF_GetSignatureCount 는 최상위
// /Fields 의 /FT /Sig 를 값과 무관하게 세고, /Kids 아래(상속 /FT) 서명은 놓친다
struct SignatureScan {
  int signed_fields = 0;      // /FT /Sig(상속 포함) + /V 가 사전
  int empty_fields = 0;       // /FT /Sig 이고 /V 가 사전이 아님 (정보용)
  bool doc_mdp = false;       // /Root /Perms /DocMDP — 인증 서명
  bool usage_rights = false;  // /Root /Perms /UR3 (또는 /UR) — Reader 확장 기능
  // 비증분 저장이 깨뜨릴 서명 수. /DocMDP 는 보통 서명 칸의 /V 와 같은 사전이라 칸이 없을 때만
  // 더한다
  [[nodiscard]] int preserved() const {
    return signed_fields + (usage_rights ? 1 : 0) + (doc_mdp && signed_fields == 0 ? 1 : 0);
  }
};

// OnPdf 주석(/NM onpdf-…) 가운데 모양(/AP /N)이 없는 것이 있는 쪽 (#376, 0 기준 오름차순). 쪽
// 콘텐츠는 해석하지 않는다. page_count 는 qpdf 가 센 쪽 수 — PDFium 과 다르면 쓰지 않는다
struct MissingAppearances {
  std::vector<int> pages;
  int page_count = 0;
};

// FreeText 주석 사전 가운데 PDFium 공개 API 로 못 읽는 값 (#390): /C(AP 가 있으면 GetColor 가
// 실패한다)·/BS /W·/IT·/CL·/RC. 쪽·NM(없으면 index) 로 엔진이 찾는다
struct FreeTextScan {
  int page = 0;
  int index = 0;  // 그 쪽 /Annots 의 index (NM 이 없을 때의 열쇠)
  std::string nm;
  std::optional<Color> fill;  // /C (알파 = /CA, 없으면 255). 빈 배열 = 없음
  double bs_width = -1.0;     // /BS /W (없으면 -1)
  bool typewriter = false;    // /IT /FreeTextTypewriter
  bool callout = false;       // /CL 있음
  bool rich_text = false;     // /RC 있음
};

// Line·PolyLine 주석 사전 가운데 PDFium 공개 API 로 못 읽는 값 (#391): /C(AP 가 있으면 GetColor 실패)
// ·/CA·/IC·/LE·/BS /W·/BS /D·/LL·/Cap. 점은 FPDFAnnot_GetLine/GetVertices 로 읽으므로 담지 않는다
struct LineScan {
  int page = 0;
  int index = 0;
  std::string nm;
  bool polyline = false;
  std::string le_start = "None", le_end = "None";  // /LE 이름. 없으면 "None"
  double bs_width = -1.0;                          // /BS /W (없으면 -1)
  std::vector<double> dash;                        // /BS /D
  Color color{0, 0, 0, 255};                       // /C (없으면 검정), 알파 = /CA (없으면 255)
  std::optional<Color> interior;                   // /IC
  bool has_bs = false;
  bool has_leader = false;  // /LL ≠ 0 ∨ /Cap true
};

// 열 때 한 번의 qpdf 파싱으로 여러 검사 (#121·#165·#185·#256·#281·#415). 파싱이 비용의 거의
// 전부라(코퍼스 최대 1.1초, 디버그) 따로 열지 않는다. 검사는 서로 격리된다 — 한쪽이 구조 오류로
// 실패해도 다른 쪽은 남는다 (AcroForm 이 깨진 파일이 렌더 위험 거절(#121)을 빼면 안 된다). 실패한
// 쪽은 nullopt
struct DocumentScan {
  std::optional<std::vector<RenderHazard>> hazards;
  std::optional<SignatureScan> signatures;
  // 입력 암호가 소유자(권한) 키에 맞았다 — 암호화 문서에서만 의미 (#185). PDFium 은 "소유자로
  // 열었음" 과 "권한을 전부 허용한 문서를 사용자로 열었음" 을 구별하지 못한다
  std::optional<bool> owner_password_matched;
  // 목차 원본 제목 (#256, outline_titles 와 같은 순회). 쪽 트리·목차를 읽지 못하면 nullopt — 열기
  // 때 한 파싱으로 목차 편집 가능 여부(unwritable)까지 정한다 (리뷰 W1: 따로 열면 파싱이 두 번)
  std::optional<std::vector<std::string>> outline_titles;
  // 열 때 스냅샷 (#281): 스캔이 돌았으면 kOk/kWarned 중 하나로 반드시 채워진다. 기본 kUnreadable
  // 은 "스캔 자체가 실패한 경로" 와 안전하게 맞는 값 (그때는 scan_document 가 오류를 돌려준다)
  QpdfHealth qpdf_health = QpdfHealth::kUnreadable;
  std::vector<std::string> qpdf_warnings;  // kWarned 일 때 qpdf 경고 원문
  // 저장 전 AP 확인(#53)이 볼 쪽 (#376·#415, scan_missing_appearances 와 같은 순회). 첫 저장이
  // 같은 바이트를 다시 파싱하지 않게 열 때 함께 읽는다. 쪽 트리를 못 읽으면 nullopt
  std::optional<MissingAppearances> missing_appearances;
  // FreeText 사전 값 (#390, 같은 순회). 쪽 트리를 못 읽으면 nullopt
  std::optional<std::vector<FreeTextScan>> freetexts;
  // Line·PolyLine 사전 값 (#391, 같은 순회)
  std::optional<std::vector<LineScan>> lines;
};

using ProgressFn = std::function<void(int percent)>;  // 작업 스레드에서 호출된다

// 콘텐츠 스트림 수술 (#65): 쪽(과 그 쪽의 n 번째 Form XObject) 콘텐츠에서 "비어 있지 않은 텍스트
// 표시 연산자" (Tj/TJ/'/") 를 순번으로 골라 그 연산자만 바이트 단위로 지운다. 나머지 바이트는
// 그대로(PDFium 재생성 손실 없음). 순번 = 컨테이너 안 표시 연산자 순서 = PDFium 텍스트 객체 순서
// (호출자가 개수 일치를 검사한다)

// 새 객체(우리가 덧붙인 표시 연산자)에 자간을 넣는다 (#77): `<cs> Tc <피연산자> TJ 0 Tc`.
// char_space 는 텍스트 공간 단위(Tc). TJ 커닝이 아니라 Tc 인 이유: PDFium 텍스트 추출은 커닝 간격이
// 문턱을 넘으면 공백을 끼워 "C h a r" 가 되지만 Tc 는 기본 간격으로 본다(CalculateBaseSpace). 대신
// PDFium 재생성(그 객체를 옮기거나 크기를 바꿀 때)은 Tc 를 쓰지 않아 자간이 사라진다 → 엔진이 마크
// ls 로 다시 넣는다(#87). 그 연산자 시점의 유효 Tc 가 이미 char_space 면 건드리지 않는다(멱등)
struct ShowOpFit {
  int container =
      -1;  // -1 = 쪽만 적용한다 (Form 안의 새 객체는 만들지 않으므로 container ≥ 0 은 무시된다)
  int ordinal = 0;
  double char_space = 0.0;
};
// 아래 내용 내리기 (#252): 쪽 콘텐츠의 객체를 쪽 사용자 좌표로 (0, dy) 옮긴다 — 제자리 수술이라
// 원본 연산자는 그대로다. 표시 연산자는 앞뒤 `tx ty Td … −tx −ty Td`(텍스트 공간 역변환),
// 이미지·Form Do·인라인 이미지·셰이딩(sh)·칠하는 경로 묶음은 `q 1 0 0 1 tx ty cm … Q`(CTM 역변환).
// 순번은 종류별 콘텐츠 순서 (텍스트 = 비어 있지 않은 표시 연산자, 이미지 = Do(이미지)+인라인, Form
// = Do(Form), 경로 = 칠하기 연산자 S s f F f* B B* b b*(n 제외), 셰이딩 = sh). *_count 는 PDFium 이
// 센 개수 — 다르면 거절
struct ContentShift {
  double dy = 0.0;
  std::set<int> text_ordinals;
  std::set<int> image_ordinals;
  std::set<int> form_ordinals;
  std::set<int> path_ordinals;
  std::set<int> shading_ordinals;
  int image_count = 0;
  int form_count = 0;
  int path_count = 0;
  int shading_count = 0;
};
struct ShowOpSurgery {
  std::set<int> page_ordinals;
  std::map<int, std::set<int>>
      form_ordinals;  // 쪽의 Form Do 순번(이미지 Do 제외) → 그 Form 안 순번
  std::vector<ShowOpFit> fits;
  std::optional<ContentShift> shift;       // 쪽 콘텐츠만 (#252)
  std::map<int, ExpectedPlaces> expected;  // container → 고칠 순번의 PDFium 위치 (#393)
};
struct SurgeryReport {
  std::vector<std::uint8_t> bytes;
  int fitted = 0;                    // 자간(Tc)을 넣은 연산자 수
  int already_fitted = 0;            // 유효 Tc 가 이미 목표 값이라 건너뛴 fit 수 (#87)
  int page_show_ops = 0;             // 쪽 콘텐츠의 비어 있지 않은 표시 연산자 수
  std::map<int, int> form_show_ops;  // 수술한 Form 별
  int needs_displacement =
      0;  // 지운 연산자 뒤 같은 BT 의 표시 연산자가 위치 연산자 없이 이어진다 (밀림 — 거절)
  int shared_forms = 0;    // 수술 대상 Form 이 다른 쪽에서도 쓰인다 (거절)
  int shared_content = 0;  // 쪽 콘텐츠 스트림을 다른 쪽과 공유한다 — 쪽 스트림을 고칠 때만 (거절)
  // 내리기(#252) 거절 사유 — 비면 성공(shift 가 없으면 늘 빈다): "count"(종류별 개수가 PDFium 과
  // 다름) | "displacement"(옮길 표시 연산자 앞뒤로 같은 BT 의 글이 위치 연산자 없이 이어짐) |
  // "in-text-object"(BT 안의 Do·경로·sh) | "clip"(클립 경로 묶음) | "singular"(역행렬 없음) |
  // "missing"(요청한 순번이 없다)
  std::string shift_refusal;
  int shifted = 0;  // 감싼 연산자(묶음) 수
  // 위치 대조(#393)에서 처음 어긋난 순번 — 비면 전부 제자리. 개수 비교(page_show_ops)를 먼저 본다
  std::string place_mismatch;
};

// ---- 글자 코드 치환 (#394) ----
// 표시 연산자의 문자열 안에서 글자 하나의 코드 바이트만 바꾼다. TJ 커닝·연산자·다른 바이트는 그대로
struct CodeSwap {
  int container = -1;
  int ordinal = 0;
  int glyph = 0;        // 그 연산자의 코드 순번 (0부터)
  int glyph_count = 0;  // PDFium 이 센 글리프 수 — 코드 수와 같아야 한다
  char32_t from = 0;    // 지금 글자 — 글꼴 대응표의 글자와 같아야 한다
  char32_t to = 0;
};
struct CodeSwapPlan {
  std::vector<CodeSwap> swaps;
  std::map<int, int> text_counts;          // container → PDFium 텍스트 객체 수
  std::map<int, ExpectedPlaces> expected;  // container → 고칠 순번의 위치 (#393)
};
struct CodeSwapReport {
  std::vector<std::uint8_t> bytes;
  // 비면 성공. "shared-form" | "shared-content" | "content-mismatch" | "object-map-mismatch" |
  // "glyph-mismatch" | "unsupported-encoding" | "vertical" | "no-code"(글꼴 대응표에 새 글자가
  // 없거나 코드가 여럿) | "width"(폭이 달라 뒤 글자가 눈에 띄게 밀린다) | "syntax" | "dangling"
  std::string refusal;
};

// ---- 리댁션 수술 (#207) ----
// 표시 연산자 하나에서 지울 글리프 구간. 글리프 index 는 그 연산자의 코드 순서(0부터). adjust 는
// 지운 글리프 자리에 넣을 TJ 수치(천분율 텍스트 공간, 다음 글리프 위치가 그대로이도록 음수)
struct GlyphRun {
  int first = 0;
  int count = 0;
  double adjust = 0.0;
};
struct ShowOpRedaction {
  int ordinal = 0;
  int glyph_count = 0;                // 엔진(PDFium)이 센 글리프 수 — 문자열 코드 수와 같아야 한다
  bool whole = false;                 // 전부 지운다 (글리프 구간 대신 연산자 자체를 공백으로)
  std::vector<GlyphRun> runs;         // first 오름차순, 겹치지 않음
  std::optional<double> tail_adjust;  // 마지막 구간이 문자열 끝까지일 때 뒤 연산자용 보정 (없으면
                                      // 같은 BT 에서 이어지는 표시 연산자가 있을 때 거절)
};
struct RedactionSurgery {
  int page_index = 0;
  std::map<int, std::vector<ShowOpRedaction>> show_ops;  // container(-1 쪽, n = n번째 Form Do)
  std::map<int, std::set<int>> image_ordinals;  // container → 지울 이미지 순번 (Do 이미지 + 인라인)
  std::map<int, int> image_counts;              // container → PDFium 이미지 객체 수 (검증)
  std::map<int, int> text_counts;               // container → PDFium 텍스트 객체 수 (검증)
  std::map<int, ExpectedPlaces> expected;       // container → 고칠 순번의 PDFium 위치 (#393)
};
struct RedactionReport {
  std::vector<std::uint8_t> bytes;  // dry_run 이면 비어 있다
  std::string refusal;    // 비면 성공. "shared-form" | "shared-content" | "unsupported-encoding" |
                          // "glyph-mismatch" | "image-mismatch" | "content-mismatch" |
                          // "displacement" | "dangling" | "alternate-text" |
                          // "object-map-mismatch"(순번의 위치가 다르다, #393)
  int refused_page = -1;  // refusal 이 난 쪽
  int refused_container = -1;  // 그 컨테이너
  int refused_ordinal = -1;    // 그 연산자(텍스트) 또는 이미지 순번
  int glyphs_removed = 0;
  int images_removed = 0;
  int shared_images = 0;  // 지웠지만 다른 쪽·Form 이 참조해 파일에 남는 XObject
  int shared_forms = 0;
};

// 쪽 콘텐츠 순서 바꾸기 (#331): OnPdf 가 넣은 이미지 하나의 마크 블록(BDC … EMC)을 잘라 /Contents
// 의 맨 앞(모든 내용 뒤에 깔림) 또는 맨 뒤(위에 얹힘)의 자기 스트림으로 옮긴다. 다른 연산자의
// 바이트는 바꾸지 않는다
struct ReorderReport {
  std::vector<std::uint8_t> bytes;
  // 비면 성공. "not-found" | "mixed"(블록이 다른 것도 그린다) | "unbalanced" | "clip" | "singular"
  // | "dangling" | "already"(이미 그 자리)
  std::string refusal;
};

// 원본 객체 자리 바꾸기 (#463 이미지·#465 글): 고른 객체를 그리는 연산자의 좌표만 고친다. 다른
// 연산자의 바이트는 그대로다
struct ContentRelocation {
  std::optional<int> image;  // 쪽 이미지 순번 (Do 이미지 + 인라인)
  std::map<int, PlaceBox> text;  // 비어 있지 않은 표시 연산자 순번 → 글 상자 (쪽 사용자 좌표)
  int image_count = 0;  // PDFium 이미지·글 객체 수 (검증)
  int text_count = 0;
  // 쪽 사용자 좌표에서 옛 자리 → 새 자리. 글이 있으면 이동만 (선형부 = 단위 행렬)
  std::array<double, 6> transform{1, 0, 0, 1, 0, 0};
  PlaceBox page_box{};  // 보이는 쪽 (left, bottom, right, top) — 이보다 넓은 클립은 무시한다
  ExpectedPlaces expected;  // 고칠 순번의 PDFium 위치 (#393)
};
struct RelocationReport {
  std::vector<std::uint8_t> bytes;
  // 비면 성공. "shared-content" | "dangling" | "count" | "object-map-mismatch" | "in-text-object" |
  // "singular" | "font"(글꼴 크기를 모르거나 세로쓰기) | "clip"(함께 옮길 수 없는 클립이 새 자리를
  // 자른다)
  std::string refusal;
};

class QpdfTools {
 public:
  // inputs[0] 이 주 입력: 그 문서의 목차·메타데이터·폼을 보존하고 나머지 입력의 쪽을 순서대로
  // 덧붙인다. 결과는 암호 없는 평문. 모든 입력은 추출이 허용돼야 한다(권한 비트 5,
  // kPermissionDenied). 암호가 틀리면 kPasswordRequired(메시지에 파일 이름)
  // security (#195): 결과 보안 — 기본 평문
  [[nodiscard]] static Result<JobReport> merge(const std::vector<StructureInput>& inputs,
                                               const std::filesystem::path& output,
                                               const ProgressFn& progress = {},
                                               const OutputSecurity& security = {});
  // input 의 range 쪽만 output 으로 (분할의 한 조각)
  [[nodiscard]] static Result<JobReport> extract(const StructureInput& input, PageRange range,
                                                 const std::filesystem::path& output,
                                                 const ProgressFn& progress = {},
                                                 const OutputSecurity& security = {});
  // input 의 여러 범위를 차례로 output 하나로 (쪽 추출). 범위가 비거나 잘못되면 kInvalidArgument
  [[nodiscard]] static Result<JobReport> extract(const StructureInput& input,
                                                 const std::vector<PageRange>& ranges,
                                                 const std::filesystem::path& output,
                                                 const ProgressFn& progress = {},
                                                 const OutputSecurity& security = {});
  // 구조 검사. 경고(손상 복구 등)는 성공으로 보고 report.warnings 에 담는다. 오류는 kJobFailed
  [[nodiscard]] static Result<JobReport> check(const std::filesystem::path& file,
                                               std::string_view password = {});
  // input 을 output 으로 다시 쓴다: 트레일러에서 닿는 객체만 남고(취소한 텍스트의 폰트 같은 미참조
  // 객체 폐기) 암호화·객체 스트림은 입력대로. 손상 복구 경고는 성공(report.warnings). 암호가 틀리면
  // kPasswordRequired. output 은 input 과 달라야 한다 (#61)
  [[nodiscard]] static Result<JobReport> rewrite(const std::filesystem::path& input,
                                                 const std::filesystem::path& output,
                                                 std::string_view password = {},
                                                 const RewriteOptions& options = {});
  [[nodiscard]] static Result<FontCensus> font_census(const std::filesystem::path& file,
                                                      std::string_view password = {});
  // 그림 XObject 목록 (#473, 테스트·진단용). 객체 번호 순
  [[nodiscard]] static Result<std::vector<ImageCensusEntry>> image_census(
      const std::filesystem::path& file, std::string_view password = {});
  // 메모리 입출력. 암호화는 유지(password 로 연다). 실패는 kJobFailed, 쪽 범위 밖은
  // kInvalidArgument (#65)
  [[nodiscard]] static Result<SurgeryReport> remove_text_show_ops(
      const std::vector<std::uint8_t>& in, std::string_view password, int page_index,
      const ShowOpSurgery& ops);
  // 리댁션 수술 (#207): 여러 쪽의 표시 연산자를 글리프 단위로 자르고(TJ 보정) 이미지 연산자를
  // 지운다. 참조가 사라진 /XObject 항목은 자원에서 뺀다(다시 쓰면 객체도 떨어진다). dry_run 이면
  // 검사·집계만. 거절은 오류가 아니라 report.refusal (문서 구조 문제는 kJobFailed)
  [[nodiscard]] static Result<RedactionReport> redact_content(
      const std::vector<std::uint8_t>& in, std::string_view password,
      const std::vector<RedactionSurgery>& pages, bool dry_run);
  // 글자 코드 치환 (#394). 거절은 오류가 아니라 report.refusal — 호출자는 보통 수술로 돌아간다
  [[nodiscard]] static Result<CodeSwapReport> swap_codes(const std::vector<std::uint8_t>& in,
                                                         std::string_view password, int page_index,
                                                         const CodeSwapPlan& plan);
  // 원본 객체 옮기기·크기 (#463·#465). 거절은 오류가 아니라 report.refusal
  [[nodiscard]] static Result<RelocationReport> relocate(const std::vector<std::uint8_t>& in,
                                                         std::string_view password, int page_index,
                                                         const ContentRelocation& edit);
  // mark_id = 마크 "OnPdf" 의 id. 옮긴 자리의 좌표 변환이 원래 자리와 다르면(닫히지 않은 cm 이 남은
  // 콘텐츠 — Chrome 이 만든 PDF) 새 스트림 머리에 보정 cm 을 넣는다. 거절은 report.refusal
  [[nodiscard]] static Result<ReorderReport> reorder_content_stream(
      const std::vector<std::uint8_t>& in, std::string_view password, int page_index,
      std::string_view mark_id, bool to_front);
  // 쪽 콘텐츠(배열이면 이어 붙여, 필터 해제)를 돌려준다 — 진단·테스트용 (Form 안은 포함하지 않는다)
  [[nodiscard]] static Result<std::string> page_content(const std::vector<std::uint8_t>& in,
                                                        std::string_view password, int page_index);
  // 쪽(-1)과 그 쪽이 그리는 Form(Do 순번)의 연산자 위치 (#393) — 진단·테스트용
  [[nodiscard]] static Result<std::map<int, ContentPlaces>> content_places(
      const std::vector<std::uint8_t>& in, std::string_view password, int page_index);
  [[nodiscard]] static Result<int> page_count(const std::filesystem::path& file,
                                              std::string_view password = {});
  [[nodiscard]] static Result<bool> allows_extraction(const std::filesystem::path& file,
                                                      std::string_view password = {});
  // 암호화 여부 + 입력 암호가 소유자 키에 맞았는가 (#195). 암호가 틀리면 kPasswordRequired
  [[nodiscard]] static Result<PasswordAccess> password_access(const std::filesystem::path& file,
                                                              std::string_view password = {});
  // 쪽 /Annots 안에 직접(간접 참조가 아닌) 주석 사전이 몇 개인가. PDF 규격 표 30 은 간접 참조를
  // 요구한다 (#53 검증용)
  [[nodiscard]] static Result<int> direct_annotation_count(const std::filesystem::path& file,
                                                           std::string_view password = {});
  // 렌더 위험 검사 (#121): 쪽마다 /Resources(상속)·Form XObject·패턴 자신의 자원·주석 /AP 를 깊이
  // 8, 방문 집합으로 걷어 타일링 패턴(PatternType 1)의 쪽당 타일 수 ≈ 쪽 면적(MediaBox) /
  // (|XStep·YStep|·|det(Matrix)|) 를 추정한다. kMaxPatternTilesPerPage 를 넘거나 0·비유한이면
  // RenderHazard(쪽마다 가장 큰 것 하나). 열지 못하면 kPasswordRequired/kInvalidFormat — 호출자는
  // "위험 없음" 으로 두고 PDFium 에 맡긴다
  [[nodiscard]] static Result<std::vector<RenderHazard>> scan_render_hazards(
      const std::vector<std::uint8_t>& bytes, std::string_view password = {});
  // 서명 판정 (#165): AcroForm 필드 트리 전체의 서명 칸과 /Perms. 열지 못하면
  // kPasswordRequired/kInvalidFormat — 호출자는 보수적으로(서명 있음 쪽) 판단한다
  [[nodiscard]] static Result<SignatureScan> scan_signatures(const std::vector<std::uint8_t>& bytes,
                                                             std::string_view password = {});
  // 입력 암호가 소유자(권한) 키에 맞는가 (#185, qpdf ownerPasswordMatched). 암호가 틀리면
  // kPasswordRequired, 평문 문서는 거짓
  [[nodiscard]] static Result<bool> owner_password_matches(const std::vector<std::uint8_t>& bytes,
                                                           std::string_view password);
  // 목차 원본 제목 (#256): PDFium load_outline 과 같은 규칙(GetDictFor·자기 /Next 끊기·방문 집합·
  // 깊이 32·10만 개, 제목의 ' ' 이하 코드는 공백)의 전위 순회. 쪽 트리도 읽어 본다(재작성이 새
  // 대상의 쪽을 찾을 수 있는지). 열지 못하면 kPasswordRequired/kInvalidFormat
  [[nodiscard]] static Result<std::vector<std::string>> outline_titles(
      const std::vector<std::uint8_t>& bytes, std::string_view password = {});
  // AP 없는 OnPdf 주석이 있는 쪽만 (#376). 엔진은 열 때의 scan_document 결과를 쓰고 이것은 그
  // 값만 필요할 때(테스트·대조)
  [[nodiscard]] static Result<MissingAppearances> scan_missing_appearances(
      const std::vector<std::uint8_t>& bytes, std::string_view password);
  // scan_render_hazards + scan_signatures + 소유자 암호 + 목차 제목 + 건강 + AP 없는 쪽을 한 번
  // 열어서 (DocumentScan)
  [[nodiscard]] static Result<DocumentScan> scan_document(const std::vector<std::uint8_t>& bytes,
                                                          std::string_view password = {});
};

}  // namespace onpdf::engine
