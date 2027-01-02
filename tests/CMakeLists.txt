find_package(GTest CONFIG REQUIRED)

set(ONPDF_TESTDATA_DIR "${CMAKE_SOURCE_DIR}/testdata")

# onpdf_add_test(<name> [NO_GTEST_MAIN] [NO_CTEST] <sources...>)
# NO_CTEST: ctest 항목은 호출자가 따로 등록한다 (앱 테스트의 샤드, #396)
function(onpdf_add_test name)
  cmake_parse_arguments(ARG "NO_GTEST_MAIN;NO_CTEST" "" "" ${ARGN})
  add_executable(${name} ${ARG_UNPARSED_ARGUMENTS})
  target_link_libraries(${name} PRIVATE onpdf::core GTest::gtest)
  if(NOT ARG_NO_GTEST_MAIN)
    target_link_libraries(${name} PRIVATE GTest::gtest_main)
  endif()
  target_compile_definitions(${name} PRIVATE ONPDF_TESTDATA_DIR="${ONPDF_TESTDATA_DIR}")
  onpdf_set_warnings(${name})
  onpdf_set_runtime_rpath(${name})
  if(NOT ARG_NO_CTEST)
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES TIMEOUT 120)
  endif()
endfunction()

# 메인 스레드에 전역 PdfiumLibrary 를 두고 PdfiumDocument 를 직접 쓰는 테스트
onpdf_add_test(onpdf_unit_tests
  unit/pdfium_document_test.cpp
  unit/png_io_test.cpp
  unit/testdata_manifest_test.cpp
  unit/geometry_test.cpp
  unit/tile_test.cpp
  unit/page_layout_test.cpp
  unit/tile_cache_test.cpp
  unit/tile_scheduler_test.cpp
  unit/text_index_test.cpp
  unit/text_selection_test.cpp
  unit/text_page_test.cpp
  unit/search_test.cpp
  unit/compare_test.cpp
  unit/outline_test.cpp
  unit/print_layout_test.cpp
  unit/undo_stack_test.cpp
  unit/change_merge_test.cpp
  unit/image_pages_test.cpp
  unit/new_document_test.cpp
  unit/rotate_page_test.cpp
  unit/page_ops_test.cpp
  unit/delete_pages_test.cpp
  unit/duplicate_pages_test.cpp
  unit/move_pages_test.cpp
  unit/insert_blank_pages_test.cpp
  unit/insert_pages_test.cpp
  unit/annotation_test.cpp
  unit/annotation_commands_test.cpp
  unit/annotation_reply_test.cpp
  unit/annotation_freetext_test.cpp
  unit/freetext_appearance_test.cpp
  unit/annotation_line_test.cpp
  unit/line_appearance_test.cpp
  unit/annotation_stamp_test.cpp
  unit/stamp_appearance_test.cpp
  unit/ink_erase_test.cpp
  unit/reply_hiding_test.cpp
  unit/font_face_test.cpp
  unit/font_catalog_test.cpp
  unit/cff_charset_test.cpp
  unit/code_swap_test.cpp
  unit/sfnt_name_test.cpp
  unit/text_layout_test.cpp
  unit/add_text_command_test.cpp
  unit/text_object_test.cpp
  unit/text_box_commands_test.cpp
  unit/text_line_test.cpp
  unit/text_line_commands_test.cpp
  unit/replace_matches_test.cpp
  unit/byte_store_test.cpp
  unit/read_page_test.cpp
  unit/line_runs_test.cpp
  unit/paragraph_test.cpp
  unit/page_object_test.cpp
  unit/form_test.cpp
  unit/object_commands_test.cpp
  unit/object_map_test.cpp
  unit/form_commands_test.cpp
  unit/form_appearance_test.cpp
  unit/page_ranges_test.cpp
  unit/qpdf_tools_test.cpp
  unit/render_hazard_test.cpp
  unit/save_test.cpp
  unit/document_security_test.cpp
  unit/structure_test.cpp
  unit/compress_test.cpp
  unit/compress_plan_test.cpp
  unit/resample_test.cpp
  unit/dark_paper_test.cpp
  unit/redaction_test.cpp
  unit/redaction_commands_test.cpp
  unit/outline_edit_test.cpp
  unit/page_decorations_test.cpp
  unit/fs_sync_test.cpp
  unit/file_access_test.cpp
)
target_compile_definitions(onpdf_unit_tests PRIVATE ONPDF_TEST_GLOBAL_PDFIUM=1)
target_link_libraries(onpdf_unit_tests PRIVATE onpdf::edit)
target_include_directories(onpdf_unit_tests PRIVATE ${CMAKE_SOURCE_DIR}/core/src/engine)  # cff_charset·fnv 내부 헤더 (#73)
target_include_directories(onpdf_unit_tests PRIVATE ${CMAKE_SOURCE_DIR}/edit/src)  # sfnt_name 내부 헤더 (#175)
set_tests_properties(onpdf_unit_tests PROPERTIES COST 100)  # 세 번째로 긴 항목(Windows 59초) — 병렬 순서 힌트 (#413)

onpdf_add_test(onpdf_render_tests NO_GTEST_MAIN
  render/render_test_main.cpp
  render/render_regression_test.cpp
  render/tile_stitch_test.cpp
)
target_compile_definitions(onpdf_render_tests PRIVATE ONPDF_TEST_GLOBAL_PDFIUM=1)
target_link_libraries(onpdf_render_tests PRIVATE onpdf::edit)

# PdfiumWorker 가 자기 스레드에서 라이브러리를 만들므로 전역 환경 없이 분리한다
# 왕복: 열기 → 저장 → 다시 열기 (manifest 전체)
onpdf_add_test(onpdf_roundtrip_tests
  roundtrip/roundtrip_test.cpp
)
target_compile_definitions(onpdf_roundtrip_tests PRIVATE ONPDF_TEST_GLOBAL_PDFIUM=1)
target_link_libraries(onpdf_roundtrip_tests PRIVATE onpdf::edit)

# 코퍼스 왕복 (#119): testdata/corpus.tsv 의 공개 PDF — 파일은 fetch_corpus.py 로 받고 없으면 SKIP
onpdf_add_test(onpdf_corpus_tests NO_CTEST
  roundtrip/corpus_test.cpp
)
target_compile_definitions(onpdf_corpus_tests PRIVATE ONPDF_TEST_GLOBAL_PDFIUM=1)
target_link_libraries(onpdf_corpus_tests PRIVATE onpdf::edit)  # 찾아 바꾸기 (#467)
# 260개 × 5 테스트를 한 항목으로 돌리면 병렬 ctest(#411)에서도 그 항목(Windows 266초)이 전체 시간이다(#413)
# → 앱 테스트(#396)처럼 gtest 샤딩으로 ctest 항목 ONPDF_CORPUS_TEST_SHARDS 개(onpdf_corpus_tests_<k>).
# 샤드는 테스트 순번(파일 순 × 테스트 종류)으로 나뉜다 — 한 파일(pdfjs/bug1978317.pdf)이 코퍼스 시간의
# 절반이라 그 파일의 테스트가 몰린 샤드가 길다(로컬 6.5·18.7·7.3초). COST 는 비용 기록이 없는 첫 실행(CI)
# 에서 긴 항목을 먼저 시작시키는 힌트 — 없으면 정의 순서라 앱 샤드가 맨 뒤에 시작한다. 라벨 corpus 유지
set(ONPDF_CORPUS_TEST_SHARDS 3 CACHE STRING "Number of ctest items the corpus tests are sharded into")
math(EXPR _last_corpus_shard "${ONPDF_CORPUS_TEST_SHARDS} - 1")
foreach(_shard RANGE 0 ${_last_corpus_shard})
  add_test(NAME onpdf_corpus_tests_${_shard} COMMAND onpdf_corpus_tests)
  set_tests_properties(onpdf_corpus_tests_${_shard} PROPERTIES
    ENVIRONMENT "GTEST_TOTAL_SHARDS=${ONPDF_CORPUS_TEST_SHARDS};GTEST_SHARD_INDEX=${_shard}"
    TIMEOUT 600 LABELS corpus COST 200)
endforeach()

# 독립 엔진 호환 (#173): QA 체크리스트 E 절 저장본을 Poppler(pdftoppm·pdftotext·pdffonts)로 확인.
# 도구가 없으면 SKIP, ONPDF_POPPLER_REQUIRED=1 이면 실패 (CI linux-x64)
onpdf_add_test(onpdf_compat_tests
  compat/compat_test.cpp
)
target_compile_definitions(onpdf_compat_tests PRIVATE ONPDF_TEST_GLOBAL_PDFIUM=1)
target_link_libraries(onpdf_compat_tests PRIVATE onpdf::edit)
set_tests_properties(onpdf_compat_tests PROPERTIES TIMEOUT 300 LABELS compat)
# CoreGraphics 엔진 (#179): macOS 미리보기·Safari 가 쓰는 렌더러(CoreGraphics)·추출기(PDFKit)를 부르는
# 테스트 보조 도구. macOS 에서만 빌드하고, 다른 플랫폼은 ONPDF_CG_TOOL 이 비어 그 엔진을 SKIP 한다
if(APPLE)
  enable_language(OBJCXX)
  add_executable(onpdf_cg_tool compat/cg_tool.mm)
  target_compile_options(onpdf_cg_tool PRIVATE -fobjc-arc)
  target_link_libraries(onpdf_cg_tool PRIVATE
    "-framework Foundation" "-framework CoreGraphics" "-framework ImageIO" "-framework PDFKit")
  add_dependencies(onpdf_compat_tests onpdf_cg_tool)
  target_compile_definitions(onpdf_compat_tests PRIVATE
    ONPDF_CG_TOOL="$<TARGET_FILE:onpdf_cg_tool>")
endif()

onpdf_add_test(onpdf_worker_tests
  unit/pdfium_worker_test.cpp
  unit/document_handle_test.cpp
)

# 렌더 자식 프로세스 (#137): 자식 실행 파일은 이 테스트 바이너리 자신 (main 이 --render-child 분기)
onpdf_add_test(onpdf_render_process_tests NO_GTEST_MAIN
  unit/render_process_test.cpp
)

# Qt app 로직 테스트 (위젯 없음, offscreen 플랫폼). ONPDF_BUILD_APP=ON 일 때만.
if(ONPDF_BUILD_APP)
  onpdf_add_test(onpdf_app_tests NO_GTEST_MAIN NO_CTEST
    app/test_main.cpp
    app/i18n_test.cpp
    app/replace_test.cpp
    app/qt_image_test.cpp
    app/document_session_test.cpp
    app/document_view_test.cpp
    app/search_test.cpp
    app/command_match_test.cpp
    app/command_palette_test.cpp
    app/context_menu_test.cpp
    app/view_control_bar_test.cpp
    app/selection_layout_test.cpp
    app/start_page_test.cpp
    app/sidebar_test.cpp
    app/print_test.cpp
    app/print_preview_test.cpp
    app/edit_test.cpp
    app/document_tabs_test.cpp
    app/tab_lifetime_test.cpp
    app/tab_resources_test.cpp
    app/tab_extras_test.cpp
    app/annotation_test.cpp
    app/merge_split_test.cpp
    app/compare_test.cpp
    app/repair_test.cpp
    app/compress_test.cpp
    app/document_security_test.cpp
    app/password_prep_test.cpp
    app/text_tool_test.cpp
    app/text_line_tool_test.cpp
    app/image_tool_test.cpp
    app/object_actions_test.cpp
    app/right_panel_test.cpp
    app/annotation_reply_test.cpp
    app/undo_history_test.cpp
    app/image_pages_test.cpp
    app/new_document_test.cpp
    app/page_image_test.cpp
    app/inline_editor_test.cpp
    app/freetext_test.cpp
    app/line_test.cpp
    app/stamp_test.cpp
    app/eraser_test.cpp
    app/snapshot_test.cpp
  app/page_tab_test.cpp
  app/recent_documents_test.cpp
    app/file_access_test.cpp
    app/form_tool_test.cpp
    app/stall_test.cpp
    app/settings_test.cpp
    app/crash_report_test.cpp
    app/recovery_test.cpp
    app/render_process_test.cpp
    app/design_test.cpp
    app/top_bar_test.cpp
    app/side_panel_test.cpp
    app/status_strip_test.cpp
    app/redaction_tool_test.cpp
    app/outline_edit_test.cpp
    app/page_decorations_test.cpp
  )
  target_link_libraries(onpdf_app_tests PRIVATE onpdf_app_lib)
  # 510개쯤이 Windows 러너 속도에 따라 165~345초 걸려 한 항목의 상한(300초)에 닿았다(#396) → gtest 샤딩으로
  # ctest 항목 ONPDF_APP_TEST_SHARDS 개(onpdf_app_tests_<k>), 각각 상한 300초. 샤드는 gtest 가 테스트 순번으로
  # 나누므로(GTEST_SHARD_INDEX) 새 테스트는 자동으로 분배되고, 항목이 여럿이라 ctest -j 로 병렬도 가능하다.
  # 멈춘 테스트는 test_main 이 하나당 120초에 끊으므로 이 상한은 한 샤드의 합에만 걸린다.
  # 전체를 돌리려면 `ctest --preset dev-app -R onpdf_app_tests`, 하나만은 실행 파일에 --gtest_filter
  set(ONPDF_APP_TEST_SHARDS 4 CACHE STRING "Number of ctest items the app tests are sharded into")
  math(EXPR _last_shard "${ONPDF_APP_TEST_SHARDS} - 1")
  foreach(_shard RANGE 0 ${_last_shard})
    add_test(NAME onpdf_app_tests_${_shard} COMMAND onpdf_app_tests)
    set_tests_properties(onpdf_app_tests_${_shard} PROPERTIES
      ENVIRONMENT "QT_QPA_PLATFORM=offscreen;GTEST_TOTAL_SHARDS=${ONPDF_APP_TEST_SHARDS};GTEST_SHARD_INDEX=${_shard}"
      TIMEOUT 300 COST 300)  # 가장 긴 항목(Windows 82~130초)이라 먼저 시작 (#413)
  endforeach()
  # 번역 누락 검사 (#8): 소스의 tr() 와 app/i18n/*.ts 가 맞는지, 한국어 번역이 다 찼는지
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME i18n_check
      COMMAND Python3::Interpreter ${CMAKE_SOURCE_DIR}/scripts/check_translations.py
        --lupdate $<TARGET_FILE:Qt6::lupdate>
        --source-dir ${CMAKE_SOURCE_DIR}/app
        --ts ${CMAKE_SOURCE_DIR}/app/i18n/onpdf_ko.ts
        --plurals ${CMAKE_SOURCE_DIR}/app/i18n/onpdf_en.ts)
  endif()
endif()

# ---- Spike (#43): 한글 폰트 임베딩. 제품 코드가 아니며 PDFium 헤더를 직접 쓴다. ctest 에는 넣지 않는다 ----
if(ONPDF_BUILD_SPIKES)
  add_executable(onpdf_spike_korean_text spike/korean_text_spike.cpp spike/image_object_spike.cpp spike/form_fill_spike.cpp)
  target_link_libraries(onpdf_spike_korean_text PRIVATE onpdf::core GTest::gtest GTest::gtest_main pdfium)
  target_compile_definitions(onpdf_spike_korean_text PRIVATE ONPDF_TESTDATA_DIR="${ONPDF_TESTDATA_DIR}" ONPDF_TEST_GLOBAL_PDFIUM=1)
  onpdf_set_warnings(onpdf_spike_korean_text)
  onpdf_set_runtime_rpath(onpdf_spike_korean_text)

  # Spike (#55): 기존 텍스트 줄 단위 수정 — 코퍼스 측정 도구(gtest 아님)
  add_executable(onpdf_spike_text_edit spike/text_edit_spike.cpp spike/text_edit_surgery.cpp)
  # qpdf 는 onpdf_core 가 이미 링크한다(정적). 헤더 경로만 가져온다 — 링크 인터페이스의 맨이름 z;jpeg 를 피하려고
  find_package(qpdf CONFIG REQUIRED)
  if(TARGET qpdf::libqpdf)
    set(_spike_qpdf qpdf::libqpdf)
  else()
    set(_spike_qpdf qpdf::libqpdf_static)
  endif()
  get_target_property(_spike_qpdf_inc ${_spike_qpdf} INTERFACE_INCLUDE_DIRECTORIES)
  target_include_directories(onpdf_spike_text_edit PRIVATE ${_spike_qpdf_inc})
  target_link_libraries(onpdf_spike_text_edit PRIVATE onpdf::core pdfium)
  onpdf_set_warnings(onpdf_spike_text_edit)
  onpdf_set_runtime_rpath(onpdf_spike_text_edit)

  # Spike (#55 후속): M3 객체 편집의 재생성 손실 — 제품 엔진으로 측정
  add_executable(onpdf_spike_m3_regen spike/m3_regen_spike.cpp)
  target_link_libraries(onpdf_spike_m3_regen PRIVATE onpdf::core)
  onpdf_set_warnings(onpdf_spike_m3_regen)
  onpdf_set_runtime_rpath(onpdf_spike_m3_regen)

  # Spike (#135): 렌더 프로세스 격리 — 자식 프로세스 + 공유 메모리 타일 왕복, 크래시·멈춤 복구 (POSIX 만)
  if(NOT WIN32)
    add_executable(onpdf_spike_process_isolation spike/process_isolation_spike.cpp)
    target_link_libraries(onpdf_spike_process_isolation PRIVATE pdfium)
    onpdf_set_warnings(onpdf_spike_process_isolation)
    onpdf_set_runtime_rpath(onpdf_spike_process_isolation)
  endif()

  # Spike (#59): 미참조 폰트 정리(qpdf 재작성)·OTF/TTC 서브셋 임베딩 — core+edit, qpdf 헤더 직접
  add_executable(onpdf_spike_font_cleanup spike/font_cleanup_spike.cpp)
  target_include_directories(onpdf_spike_font_cleanup PRIVATE ${_spike_qpdf_inc})
  target_link_libraries(onpdf_spike_font_cleanup PRIVATE onpdf::core onpdf::edit GTest::gtest GTest::gtest_main)
  target_compile_definitions(onpdf_spike_font_cleanup PRIVATE ONPDF_TESTDATA_DIR="${ONPDF_TESTDATA_DIR}" ONPDF_TEST_GLOBAL_PDFIUM=1)
  onpdf_set_warnings(onpdf_spike_font_cleanup)
  onpdf_set_runtime_rpath(onpdf_spike_font_cleanup)

  # Spike (#71): CFF 후처리·TTC 면 선택·시스템 글꼴 탐색 — HarfBuzz·qpdf 헤더 직접
  find_package(harfbuzz CONFIG REQUIRED)
  add_executable(onpdf_spike_font_subst spike/font_subst_spike.cpp)
  target_include_directories(onpdf_spike_font_subst PRIVATE ${_spike_qpdf_inc})
  target_link_libraries(onpdf_spike_font_subst PRIVATE onpdf::core onpdf::edit harfbuzz::harfbuzz-subset harfbuzz::harfbuzz GTest::gtest GTest::gtest_main)
  target_compile_definitions(onpdf_spike_font_subst PRIVATE ONPDF_TESTDATA_DIR="${ONPDF_TESTDATA_DIR}" ONPDF_TEST_GLOBAL_PDFIUM=1)
  onpdf_set_warnings(onpdf_spike_font_subst)
  onpdf_set_runtime_rpath(onpdf_spike_font_subst)

  # Spike (#75): 코퍼스 줄 수정 측정 — 제품 파이프라인(core+edit)만
  add_executable(onpdf_spike_paragraph_timing spike/paragraph_timing_spike.cpp)
  target_link_libraries(onpdf_spike_paragraph_timing PRIVATE onpdf::core)
  onpdf_set_warnings(onpdf_spike_paragraph_timing)
  onpdf_set_runtime_rpath(onpdf_spike_paragraph_timing)
  add_executable(onpdf_spike_line_edit_measure spike/line_edit_measure_spike.cpp)
  target_link_libraries(onpdf_spike_line_edit_measure PRIVATE onpdf::core onpdf::edit)
  target_compile_definitions(onpdf_spike_line_edit_measure PRIVATE ONPDF_TESTDATA_DIR="${ONPDF_TESTDATA_DIR}")
  onpdf_set_warnings(onpdf_spike_line_edit_measure)
  onpdf_set_runtime_rpath(onpdf_spike_line_edit_measure)
  # Spike (#256): 목차 편집 — PDFium·qpdf 목차 순번 일치
  add_executable(onpdf_spike_outline spike/outline_spike.cpp)
  target_include_directories(onpdf_spike_outline PRIVATE ${_spike_qpdf_inc})
  target_link_libraries(onpdf_spike_outline PRIVATE onpdf::core)
  onpdf_set_warnings(onpdf_spike_outline)
  onpdf_set_runtime_rpath(onpdf_spike_outline)
  # Spike (#260): 쪽 꾸밈 — 대용량 적용 시간·크기, 텍스트 알파·Artifact 마크
  add_executable(onpdf_spike_page_deco spike/page_deco_spike.cpp)
  target_link_libraries(onpdf_spike_page_deco PRIVATE onpdf::core onpdf::edit pdfium)
  onpdf_set_warnings(onpdf_spike_page_deco)
  onpdf_set_runtime_rpath(onpdf_spike_page_deco)
  # Spike (#268): 이미지 워터마크 — 쪽마다 이미지 vs 공유 Form XObject, 이미지·Form 알파
  add_executable(onpdf_spike_image_watermark spike/image_watermark_spike.cpp)
  target_link_libraries(onpdf_spike_image_watermark PRIVATE pdfium)
  onpdf_set_warnings(onpdf_spike_image_watermark)
  onpdf_set_runtime_rpath(onpdf_spike_image_watermark)
  # Spike (#390): FreeText AP 전략 — SetAP 글꼴 자원·SetRect·글리프 외곽선 AP (PDFium·HarfBuzz 직접)
  add_executable(onpdf_spike_freetext spike/freetext_spike.cpp)
  target_link_libraries(onpdf_spike_freetext PRIVATE pdfium harfbuzz::harfbuzz)
  target_compile_definitions(onpdf_spike_freetext PRIVATE ONPDF_TESTDATA_DIR="${ONPDF_TESTDATA_DIR}")
  onpdf_set_warnings(onpdf_spike_freetext)
  onpdf_set_runtime_rpath(onpdf_spike_freetext)
  # Spike (#391): 선 주석 운반 subtype·Subtype 덮어쓰기·AP 클리핑 (PDFium 직접)
  add_executable(onpdf_spike_line spike/line_spike.cpp)
  target_link_libraries(onpdf_spike_line PRIVATE pdfium)
  onpdf_set_warnings(onpdf_spike_line)
  onpdf_set_runtime_rpath(onpdf_spike_line)
  # Spike (#392): 도장 주석 — Stamp 생성·AppendObject 이미지 AP·SetRect 이동/크기·다른 프로그램 도장 (PDFium 직접)
  add_executable(onpdf_spike_stamp spike/stamp_spike.cpp)
  target_link_libraries(onpdf_spike_stamp PRIVATE pdfium)
  onpdf_set_warnings(onpdf_spike_stamp)
  onpdf_set_runtime_rpath(onpdf_spike_stamp)
  # Spike (#473): 용량 줄이기 — 단계별 감소율·시간, Pl_DCT CMYK, 그림 자리 수집 (qpdf 직접)
  find_package(Stb REQUIRED)
  add_executable(onpdf_spike_compress spike/compress_spike.cpp)
  target_include_directories(onpdf_spike_compress PRIVATE ${_spike_qpdf_inc})
  target_include_directories(onpdf_spike_compress SYSTEM PRIVATE ${Stb_INCLUDE_DIR})
  target_link_libraries(onpdf_spike_compress PRIVATE onpdf::core)
  onpdf_set_runtime_rpath(onpdf_spike_compress)
  # Spike (#479): 어두운 종이 — PDFium 색 구성표 vs 밝기 반전 + 그림 보존 (PDFium 직접)
  add_executable(onpdf_spike_dark_paper spike/dark_paper_spike.cpp)
  target_link_libraries(onpdf_spike_dark_paper PRIVATE onpdf::core pdfium)
  onpdf_set_runtime_rpath(onpdf_spike_dark_paper)
  # Spike (#481): 문서 탭 N개 — 워커 문서·렌더 자식·화면 타일의 메모리와 전환 시간 (macOS 만)
  if(APPLE)
    add_executable(onpdf_spike_document_tabs spike/document_tabs_spike.cpp)
    target_link_libraries(onpdf_spike_document_tabs PRIVATE onpdf::core)
    onpdf_set_runtime_rpath(onpdf_spike_document_tabs)
  endif()
  # Spike (#340): 문서 위 텍스트 편집기 오버레이 — Qt 줄바꿈·글리프 판정 비용·한글 조합
  if(ONPDF_BUILD_APP)
    find_package(Qt6 REQUIRED COMPONENTS Widgets)
    add_executable(onpdf_spike_inplace_editor spike/inplace_editor_spike.cpp)
    target_link_libraries(onpdf_spike_inplace_editor PRIVATE onpdf::core onpdf::edit Qt6::Widgets)
    onpdf_set_warnings(onpdf_spike_inplace_editor)
    onpdf_set_runtime_rpath(onpdf_spike_inplace_editor)
  endif()
endif()

# 샌드박스 통합 점검 (#360): 샌드박스 권한으로 서명해 tests/sandbox/run_sandbox_check.sh 로 돌린다
# (ctest 미등록 — 서명·Launch Services 가 필요하다). CI 는 release.yml 의 macos-appstore 잡
option(ONPDF_BUILD_SANDBOX_CHECK "Build the macOS App Sandbox integration check (#360)" OFF)
if(APPLE AND ONPDF_BUILD_SANDBOX_CHECK)
  enable_language(OBJCXX)
  add_executable(onpdf_sandbox_check MACOSX_BUNDLE sandbox/sandbox_check.mm)
  set_target_properties(onpdf_sandbox_check PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/sandbox/Info.plist.in"
    MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.edgar-j-shin.onpdf.sandbox-check"
    MACOSX_BUNDLE_BUNDLE_NAME "OnPdfSandboxCheck")
  set_source_files_properties(sandbox/sandbox_check.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(onpdf_sandbox_check PRIVATE onpdf::core "-framework Cocoa")
  onpdf_set_runtime_rpath(onpdf_sandbox_check)
endif()
