# Downloads prebuilt PDFium (bblanchon/pdfium-binaries) and exposes pdfium::pdfium.
set(PDFIUM_TAG "chromium/8152" CACHE STRING "pdfium-binaries release tag")
set(PDFIUM_DIR "${CMAKE_BINARY_DIR}/_deps/pdfium")
set(PDFIUM_ARCHIVE "${CMAKE_BINARY_DIR}/_deps/pdfium-win-x64.tgz")

if(NOT EXISTS "${PDFIUM_DIR}/include/fpdfview.h")
  string(REPLACE "/" "%2F" _tag_url "${PDFIUM_TAG}")
  set(_url "https://github.com/bblanchon/pdfium-binaries/releases/download/${_tag_url}/pdfium-win-x64.tgz")
  message(STATUS "Downloading PDFium ${PDFIUM_TAG}")
  file(DOWNLOAD "${_url}" "${PDFIUM_ARCHIVE}" STATUS _st SHOW_PROGRESS)
  list(GET _st 0 _code)
  if(NOT _code EQUAL 0)
    message(FATAL_ERROR "PDFium download failed: ${_st}")
  endif()
  file(MAKE_DIRECTORY "${PDFIUM_DIR}")
  file(ARCHIVE_EXTRACT INPUT "${PDFIUM_ARCHIVE}" DESTINATION "${PDFIUM_DIR}")
endif()

add_library(pdfium::pdfium SHARED IMPORTED GLOBAL)
set_target_properties(pdfium::pdfium PROPERTIES
  IMPORTED_IMPLIB "${PDFIUM_DIR}/lib/pdfium.dll.lib"
  IMPORTED_LOCATION "${PDFIUM_DIR}/bin/pdfium.dll"
  INTERFACE_INCLUDE_DIRECTORIES "${PDFIUM_DIR}/include")

function(pdfium_copy_runtime target)
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${PDFIUM_DIR}/bin/pdfium.dll" "$<TARGET_FILE_DIR:${target}>")
endfunction()
