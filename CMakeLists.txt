cmake_minimum_required(VERSION 3.27)
project(MccBimStudio VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  add_compile_options(/W4 /permissive- /utf-8 /EHsc)
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(SQLiteCpp CONFIG REQUIRED)
find_package(httplib CONFIG REQUIRED)
find_package(glfw3 CONFIG REQUIRED)
find_package(glad CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(GTest CONFIG REQUIRED)
find_package(Stb REQUIRED)

include(FetchPdfium)

# ---- core library (model, mcp, agent, drawing, export): no UI dependencies ----
file(GLOB_RECURSE MCC_CORE_SOURCES CONFIGURE_DEPENDS
  src/core/*.cpp src/model/*.cpp src/mcp/*.cpp src/agent/*.cpp src/drawing/*.cpp src/export/*.cpp)
add_library(mcc_core STATIC ${MCC_CORE_SOURCES} src/app/version.cpp)
target_include_directories(mcc_core PUBLIC src)
target_include_directories(mcc_core PRIVATE ${Stb_INCLUDE_DIR})
target_link_libraries(mcc_core PUBLIC
  nlohmann_json::nlohmann_json spdlog::spdlog SQLiteCpp httplib::httplib glm::glm pdfium::pdfium advapi32 version)

# ---- desktop application ----
file(GLOB_RECURSE MCC_UI_SOURCES CONFIGURE_DEPENDS src/ui/*.cpp)
add_executable(mcc_studio src/app/main.cpp ${MCC_UI_SOURCES})
target_link_libraries(mcc_studio PRIVATE mcc_core glfw glad::glad imgui::imgui comdlg32)
set_target_properties(mcc_studio PROPERTIES OUTPUT_NAME "MccBimStudio")
pdfium_copy_runtime(mcc_studio)

# ---- MCP stdio shim for external clients ----
add_executable(mcc_mcp_stdio tools/mcp-stdio-shim/main.cpp)
set_target_properties(mcc_mcp_stdio PROPERTIES OUTPUT_NAME "mcc-mcp-stdio")

# ---- tests ----
enable_testing()
file(GLOB_RECURSE MCC_TEST_SOURCES CONFIGURE_DEPENDS tests/*.cpp)
add_executable(mcc_tests ${MCC_TEST_SOURCES})
target_link_libraries(mcc_tests PRIVATE mcc_core GTest::gtest GTest::gtest_main)
pdfium_copy_runtime(mcc_tests)
target_compile_definitions(mcc_tests PRIVATE MCC_SHIM_PATH="$<TARGET_FILE:mcc_mcp_stdio>" MCC_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
add_dependencies(mcc_tests mcc_mcp_stdio)
include(GoogleTest)
gtest_discover_tests(mcc_tests DISCOVERY_MODE PRE_TEST)
