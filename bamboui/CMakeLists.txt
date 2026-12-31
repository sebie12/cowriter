cmake_minimum_required(VERSION 3.22)
project(cowriter_bamboui VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(COWRITER_BUILD_GUI "Build the BamboUI desktop executable (requires libbamboo)" ON)
option(COWRITER_BUILD_TESTS "Build Catch2 unit tests" ON)
set(BAMBOO_SDK_DIR "" CACHE PATH "Path to installed BamboUI SDK (containing include/ and lib/libbamboo.so)")

find_package(CURL REQUIRED)
find_package(nlohmann_json REQUIRED)
find_package(Threads REQUIRED)

# ── Core library (pure C++20, zero UI dependency) ──────────────────────────
add_library(cowriter_core STATIC
    src/core/text_utils.cpp
    src/core/normalize.cpp
    src/core/ndjson.cpp
    src/core/api_client.cpp
    src/core/prefs.cpp
    src/core/conversation.cpp
    src/core/sources.cpp
    src/core/providers.cpp
    src/core/theme.cpp
    src/core/custom_theme.cpp
    src/core/prepare_math.cpp
    src/core/latex_prose.cpp
    src/core/project_fs.cpp
    src/controllers/chat_controller.cpp
    src/controllers/provider_controller.cpp
    src/controllers/document_controller.cpp
    src/controllers/instructions_controller.cpp
    src/controllers/project_modal_controller.cpp
    src/controllers/work_controller.cpp
    src/controllers/citations_controller.cpp
    src/controllers/latex_controller.cpp
)

target_include_directories(cowriter_core
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_link_libraries(cowriter_core
    PUBLIC
        CURL::libcurl
        nlohmann_json::nlohmann_json
        Threads::Threads
)

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(cowriter_core PRIVATE -Wall -Wextra -Wpedantic)
endif()

# ── BamboUI GUI executable ─────────────────────────────────────────────────
if(COWRITER_BUILD_GUI)
    # Auto-detect shared vendor/bamboui-sdk or vendor/bamboui/build across git worktrees
    set(_bamboo_candidates)
    if(BAMBOO_SDK_DIR)
        list(APPEND _bamboo_candidates "${BAMBOO_SDK_DIR}")
    endif()
    list(APPEND _bamboo_candidates
        "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/bamboui-sdk"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../vendor/bamboui-sdk"
        "${CMAKE_CURRENT_SOURCE_DIR}/../vendor/bamboui"
        "${CMAKE_CURRENT_SOURCE_DIR}/../../../vendor/bamboui"
    )

    set(_bamboo_include_dirs "")
    set(_bamboo_lib "")
    set(_bamboo_lib_dir "")

    foreach(_cand IN LISTS _bamboo_candidates)
        if(EXISTS "${_cand}/include/bamboo/bamboo.hpp" AND EXISTS "${_cand}/lib/libbamboo.so")
            set(_bamboo_include_dirs "${_cand}/include")
            set(_bamboo_lib "${_cand}/lib/libbamboo.so")
            set(_bamboo_lib_dir "${_cand}/lib")
            break()
        elseif(EXISTS "${_cand}/include/bamboo/bamboo.hpp" AND EXISTS "${_cand}/build/libbamboo.so")
            set(_bamboo_include_dirs "${_cand}/include" "${_cand}/build/generated")
            set(_bamboo_lib "${_cand}/build/libbamboo.so")
            set(_bamboo_lib_dir "${_cand}/build")
            break()
        endif()
    endforeach()

    if(NOT _bamboo_lib)
        message(FATAL_ERROR
            "libbamboo.so not found. Build vendor/bamboui first or pass -DBAMBOO_SDK_DIR=... "
            "(or configure with -DCOWRITER_BUILD_GUI=OFF for core/tests only).")
    endif()

    message(STATUS "Using BamboUI library: ${_bamboo_lib}")

    add_executable(cowriter_bamboui
        src/main.cpp
        src/ui/shell.cpp
        src/ui/sidebar.cpp
        src/ui/landing.cpp
        src/ui/chat_view.cpp
        src/ui/settings_view.cpp
        src/ui/documents_view.cpp
        src/ui/instructions_view.cpp
        src/ui/project_modal_view.cpp
        src/ui/work_view.cpp
        src/ui/citations_view.cpp
        src/ui/latex_view.cpp
    )

    target_include_directories(cowriter_bamboui
        SYSTEM PRIVATE
            ${_bamboo_include_dirs}
    )

    target_link_libraries(cowriter_bamboui
        PRIVATE
            cowriter_core
            ${_bamboo_lib}
            Threads::Threads
    )

    set_target_properties(cowriter_bamboui PROPERTIES
        BUILD_RPATH "${_bamboo_lib_dir}"
        INSTALL_RPATH "${_bamboo_lib_dir}"
    )

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(cowriter_bamboui PRIVATE -Wall -Wextra)
    endif()
endif()

# ── Catch2 unit tests ──────────────────────────────────────────────────────
if(COWRITER_BUILD_TESTS)
    enable_testing()
    find_package(Catch2 3 REQUIRED)

    add_executable(cowriter_tests
        tests/test_smoke.cpp
        tests/test_text_utils.cpp
        tests/test_api_client.cpp
        tests/test_domain.cpp
        tests/test_documents_controller.cpp
        tests/test_instructions_controller.cpp
        tests/test_project_modal_controller.cpp
        tests/test_work_controller.cpp
        tests/test_citations_controller.cpp
        tests/test_chat_provider_controllers.cpp
        tests/test_custom_theme_math.cpp
        tests/test_latex_controller.cpp
        tests/test_latex_prose.cpp
        tests/test_project_fs.cpp
    )

    target_link_libraries(cowriter_tests
        PRIVATE
            cowriter_core
            Catch2::Catch2WithMain
    )

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(cowriter_tests PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    add_test(NAME cowriter_tests COMMAND cowriter_tests)
endif()
