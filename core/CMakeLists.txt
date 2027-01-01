add_library(onpdf_core STATIC
  src/engine/pdfium_library.cpp
  src/engine/pdfium_document.cpp
  src/engine/pdfium_worker.cpp
  src/engine/document_handle.cpp
  src/engine/render_child.cpp
  src/engine/render_process.cpp
  src/engine/text_page.cpp
  src/engine/dest.cpp
  src/engine/text_lines.cpp
  src/engine/form_env.cpp
  src/engine/save.cpp
  src/engine/document_security.cpp
  src/engine/structure.cpp
  src/engine/compress.cpp
  src/engine/new_document.cpp
  src/engine/qpdf_tools.cpp
  src/engine/cff_charset.cpp
  src/engine/object_map.cpp
  src/engine/outline_overlay.cpp
  src/byte_store.cpp
  src/page_ranges.cpp
  src/image/png_io.cpp
  src/image/resample.cpp
  src/image/dark_paper.cpp
  src/platform/fs_sync.cpp
  src/platform/ipc.cpp
  src/platform/font_dirs.cpp
  src/platform/file_access_common.cpp
  src/view/page_layout.cpp
  src/view/tile_cache.cpp
  src/view/tile_source.cpp
  src/view/tile_scheduler.cpp
  src/view/text_index.cpp
  src/view/text_selection.cpp
  src/view/search.cpp
  src/view/compare.cpp
  src/view/outline.cpp
  src/view/print_layout.cpp
)
add_library(onpdf::core ALIAS onpdf_core)

target_include_directories(onpdf_core PUBLIC include)
# 샌드박스 파일 접근 (#360): macOS 는 Foundation·CoreText (ObjC++ — 이 .mm 하나), 그 밖은 같은 폴더
if(APPLE)
  enable_language(OBJCXX)
  target_sources(onpdf_core PRIVATE src/platform/file_access_apple.mm)
  set_source_files_properties(src/platform/file_access_apple.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  target_link_libraries(onpdf_core PUBLIC "-framework Foundation" "-framework CoreText")
else()
  target_sources(onpdf_core PRIVATE src/platform/file_access.cpp)
endif()
find_package(Threads REQUIRED)
target_link_libraries(onpdf_core PUBLIC pdfium Threads::Threads)

find_package(Stb REQUIRED)
target_include_directories(onpdf_core SYSTEM PRIVATE ${Stb_INCLUDE_DIR})

# qpdf (병합·분할·검사). 헤더는 core/engine 안에서만 포함하므로 PRIVATE. 정적 트리플릿은 libqpdf_static 만 내보낼 수 있다
find_package(qpdf CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
find_package(JPEG REQUIRED)
if(TARGET qpdf::libqpdf)
  set(ONPDF_QPDF_TARGET qpdf::libqpdf)
else()
  set(ONPDF_QPDF_TARGET qpdf::libqpdf_static)
endif()
# vcpkg 의 qpdf 설정은 zlib·libjpeg-turbo 를 맨이름("z;jpeg")으로 적어 링커 검색 경로에 없으면 실패한다 → 그 항목만 실제 타깃으로 바꾼다
get_property(ONPDF_QPDF_LINKS TARGET ${ONPDF_QPDF_TARGET} PROPERTY INTERFACE_LINK_LIBRARIES)
list(TRANSFORM ONPDF_QPDF_LINKS REPLACE "^z$" "ZLIB::ZLIB")
list(TRANSFORM ONPDF_QPDF_LINKS REPLACE "^jpeg$" "JPEG::JPEG")
set_property(TARGET ${ONPDF_QPDF_TARGET} PROPERTY INTERFACE_LINK_LIBRARIES "${ONPDF_QPDF_LINKS}")
target_link_libraries(onpdf_core PRIVATE ${ONPDF_QPDF_TARGET} ZLIB::ZLIB JPEG::JPEG)  # JPEG: 용량 줄이기의 Pl_DCT (#473)

onpdf_set_warnings(onpdf_core)
