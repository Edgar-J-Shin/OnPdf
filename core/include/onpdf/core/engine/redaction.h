#pragma once

// 리댁션 (#207). PDFium 없음 — edit·app·cli 가 쓴다.
// 표시(RedactionMark, 쪽 포인트 사각형) 아래의 글리프·이미지를 콘텐츠 스트림에서 실제로 지우고(qpdf
// 수술 → 다시 열기) 덮개 사각형을 그린다. 적용 전 바이트는 상태 토큰(DocumentStateId)으로 보관해
// 취소는 토큰 복원이다. 적용 전 preview_redaction 이 표시별로 할 수 없는 이유를 돌려준다.
//
// 지우는 범위: 쪽 직속·Form XObject 1단계의 글리프(보이지 않는 3 Tr 포함)와 이미지(Do·인라인).
// 지운 글리프를 감싼 마크 콘텐츠(BDC…EMC)의 대체 문자열(/ActualText·/Alt·/E)과 구조 트리에서 그
// 마크 콘텐츠(MCID)와 조상 요소의 같은 키도 뺀다(복사·검색이 그 문자열을 쓴다).
// 알려진 한계(지우지 않는다 — 덮개만 그린다): 벡터 경로, 메타데이터·목차·주석 밖의 문서 수준
// 문자열. 표시와 겹치는 주석·폼 칸과 2단계 이상 Form 안의 이미지는 거절한다(위에 그려지거나 수술
// 범위 밖이라 덮개 아래에 남는다). 회전한 가로 글(Tm 회전)은 지운다; 세로쓰기(Identity-V)는 거절.

#include "onpdf/core/engine/annotation.h"
#include "onpdf/core/engine/text_line.h"
#include "onpdf/core/geometry.h"

#include <string>
#include <vector>

namespace onpdf::engine {

struct RedactionMark {
  int page = -1;
  Rect rect;  // 쪽 포인트 (좌상단 원점, 회전 반영)
};

struct RedactionOptions {
  Color cover{0, 0, 0, 255};  // 덮개 색 (알파는 쓰지 않는다 — 덮개는 불투명)
  bool remove_images = true;  // 표시와 겹치는 이미지 객체를 통째로 지운다
};

// 표시를 적용할 수 없는 이유
enum class RedactionSkip {
  kNone,
  kSigned,         // 서명 문서 (증분 저장 강제 — 옛 바이트가 남는다)
  kHazard,         // 렌더 위험 쪽 (#121, 검증 렌더 불가)
  kPermission,     // 내용 수정 권한 없음
  kSharedForm,     // 다른 쪽과 공유하는 Form XObject 안의 글자
  kNestedForm,     // 2단계 이상 Form 안의 글자 (수술 범위 밖)
  kEncoding,       // 글꼴 인코딩으로 글자 경계를 나눌 수 없다 (Identity 가 아닌 CMap)
  kVertical,       // 세로쓰기
  kGlyphMismatch,  // 문자열 코드 수 ≠ PDFium 글리프 수
  kImageMismatch,  // 이미지 연산자 수 ≠ PDFium 이미지 객체 수
  kBroken,         // qpdf 가 문서(또는 쪽 콘텐츠)를 다룰 수 없다
  kSharedContent,  // 쪽 콘텐츠 스트림을 다른 쪽과 공유한다 (수술이 그 쪽들도 바꾼다)
  kAnnotation,     // 표시와 겹치는 주석·폼 칸 (쪽 내용 위에 그려져 덮개로 가려지지 않는다)
  kAlternateText,  // 마크 콘텐츠의 대체 문자열(/ActualText 등)을 인라인 사전으로 뺄 수 없다
};

[[nodiscard]] inline const char* redaction_skip_name(RedactionSkip s) noexcept {
  switch (s) {
    case RedactionSkip::kNone:
      return "";
    case RedactionSkip::kSigned:
      return "signed";
    case RedactionSkip::kHazard:
      return "hazard";
    case RedactionSkip::kPermission:
      return "permission";
    case RedactionSkip::kSharedForm:
      return "shared-form";
    case RedactionSkip::kNestedForm:
      return "nested-form";
    case RedactionSkip::kEncoding:
      return "unsupported-encoding";
    case RedactionSkip::kVertical:
      return "vertical";
    case RedactionSkip::kGlyphMismatch:
      return "glyph-mismatch";
    case RedactionSkip::kImageMismatch:
      return "image-mismatch";
    case RedactionSkip::kBroken:
      return "broken";
    case RedactionSkip::kSharedContent:
      return "shared-content";
    case RedactionSkip::kAnnotation:
      return "annotation";
    case RedactionSkip::kAlternateText:
      return "alternate-text";
  }
  return "";
}

struct MarkPreview {
  int mark = -1;  // RedactionMark 목록의 index
  RedactionSkip skip = RedactionSkip::kNone;
  int glyphs = 0;         // 지울 글리프 수
  int images = 0;         // 지울 이미지 수 (remove_images 일 때)
  int shared_images = 0;  // 그 가운데 다른 쪽·Form 도 참조해 파일에는 남는 이미지
  int whole_images = 0;   // 표시 밖으로 나가는 이미지 (전체가 지워진다 — 경고)
};

struct RedactionPreview {
  std::vector<MarkPreview> marks;  // 입력 순서
};

struct PageRedactionReport {
  int page = -1;
  int glyphs = 0;
  int images = 0;
  int shared_images = 0;
};

struct RedactionResult {
  DocumentStateId before = 0;  // 적용 전 상태 토큰 (호출자가 drop)
  std::vector<PageRedactionReport> pages;
  [[nodiscard]] int glyphs() const noexcept {
    int n = 0;
    for (const auto& p : pages) n += p.glyphs;
    return n;
  }
  [[nodiscard]] int images() const noexcept {
    int n = 0;
    for (const auto& p : pages) n += p.images;
    return n;
  }
};

}  // namespace onpdf::engine
