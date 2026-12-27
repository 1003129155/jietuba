cmake_minimum_required(VERSION 3.24)
# The version is the one line of the repository's VERSION file, which the release workflow's tag
# check and signing request also read. The project carries it into the manifest Qt generates.
file(STRINGS ${CMAKE_CURRENT_SOURCE_DIR}/../VERSION JIETUBA_APP_VERSION LIMIT_COUNT 1)
string(STRIP "${JIETUBA_APP_VERSION}" JIETUBA_APP_VERSION)
if(NOT JIETUBA_APP_VERSION MATCHES "^[0-9]+(\\.[0-9]+)*$")
    message(FATAL_ERROR "${CMAKE_CURRENT_SOURCE_DIR}/../VERSION must hold a dotted version such as 2.1.8, found \"${JIETUBA_APP_VERSION}\"")
endif()
if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET)
    # The oldest macOS the program runs on; read by project(), ignored elsewhere.
    set(CMAKE_OSX_DEPLOYMENT_TARGET 15.0)
endif()
project(JietubaCpp VERSION ${JIETUBA_APP_VERSION} LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 6.12 REQUIRED COMPONENTS Widgets Svg)
qt_standard_project_setup()
set(CMAKE_AUTOUIC OFF)
if(MSVC)
    # cl.exe compiles one source at a time unless asked; the Visual Studio generator's parallel
    # build only spreads across targets. Set before the dependencies are added so they get it too.
    add_compile_options(/MP)
endif()
# The repository root holds the version number, the Rust libraries, the icons and svg/.
get_filename_component(JIETUBA_REPO_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/.. ABSOLUTE)

# src/<package>/<module>.cpp, one folder per feature area.
file(GLOB_RECURSE JIETUBA_SOURCES CONFIGURE_DEPENDS
    src/*.cpp src/*.h src/*.inc)
list(REMOVE_ITEM JIETUBA_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/main.cpp)
if(APPLE)
    enable_language(OBJCXX)
    set(CMAKE_OBJCXX_STANDARD 20)
    set(CMAKE_OBJCXX_STANDARD_REQUIRED ON)
    file(GLOB_RECURSE JIETUBA_MAC_SOURCES CONFIGURE_DEPENDS src/*.mm)
    set_source_files_properties(${JIETUBA_MAC_SOURCES} PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    list(APPEND JIETUBA_SOURCES ${JIETUBA_MAC_SOURCES})
endif()

add_library(jietuba_lib STATIC ${JIETUBA_SOURCES} resources/settings.qrc)
set_target_properties(jietuba_lib PROPERTIES AUTORCC ON)
# The interface catalogs are embedded as they are edited; XmlTranslator reads them.
file(GLOB JIETUBA_TRANSLATION_FILES CONFIGURE_DEPENDS resources/translations/*.xml)
qt_add_resources(jietuba_lib "jietuba_runtime_resources" PREFIX "/" BASE resources
    FILES resources/core/log_translations.json resources/sounds/shutter.wav ${JIETUBA_TRANSLATION_FILES})
# The repository's svg/ is embedded as :/svg.
file(GLOB_RECURSE JIETUBA_SVG_FILES CONFIGURE_DEPENDS ${JIETUBA_REPO_ROOT}/svg/*.svg ${JIETUBA_REPO_ROOT}/svg/*.json)
qt_add_resources(jietuba_lib "jietuba_svg_resources" PREFIX "/" BASE ${JIETUBA_REPO_ROOT}
    FILES ${JIETUBA_SVG_FILES})
target_include_directories(jietuba_lib PUBLIC src)
# windows.h must not define min/max macros.
target_compile_definitions(jietuba_lib PUBLIC NOMINMAX)
target_link_libraries(jietuba_lib PUBLIC Qt6::Widgets Qt6::Svg)
if(WIN32)
    target_link_libraries(jietuba_lib PUBLIC user32 gdi32 imm32 shell32 shcore dwmapi dwrite ole32 oleaut32 oleacc winhttp version secur32 winmm)
    # The Windows Runtime activation the C++/WinRT headers in the Windows SDK call (core/startup_task).
    target_link_libraries(jietuba_lib PUBLIC runtimeobject)
endif()
# Barcode decoding: the same zxing-cpp release the reference's Python wheel is built from.
include(FetchContent)
set(ZXING_READERS ON CACHE BOOL "" FORCE)
set(ZXING_WRITERS OFF CACHE STRING "" FORCE)
set(ZXING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ZXING_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(ZXING_BLACKBOX_TESTS OFF CACHE BOOL "" FORCE)
set(ZXING_PYTHON_MODULE OFF CACHE BOOL "" FORCE)
set(ZXING_C_API OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zxing_cpp
    GIT_REPOSITORY https://github.com/zxing-cpp/zxing-cpp.git
    GIT_TAG v3.1.1  # 287c85df6f961c8efbfb5ffd736cd9457b8b890e
    GIT_SHALLOW TRUE)
set(JIETUBA_SAVED_BUILD_SHARED_LIBS ${BUILD_SHARED_LIBS})
set(BUILD_SHARED_LIBS OFF)
FetchContent_MakeAvailable(zxing_cpp)
set(BUILD_SHARED_LIBS ${JIETUBA_SAVED_BUILD_SHARED_LIBS})
set_target_properties(ZXing PROPERTIES AUTOMOC OFF)
target_link_libraries(jietuba_lib PUBLIC ZXing::ZXing)
# Shipped by scripts/build.ps1; the source directory may be a local override of the fetch.
configure_file(${zxing_cpp_SOURCE_DIR}/LICENSE ${CMAKE_BINARY_DIR}/zxing-cpp-LICENSE.txt COPYONLY)
# The Snipping Tool engine's model key is read from the oneocr package the reference pins
# (oneocr==1.0.12) instead of being kept in this repository.
FetchContent_Declare(oneocr
    GIT_REPOSITORY https://github.com/AuroraWright/oneocr.git
    GIT_TAG d1d401c3776b8cda9af71334a0bea2a7d1fe1305)  # 1.0.12
FetchContent_MakeAvailable(oneocr)
file(STRINGS ${oneocr_SOURCE_DIR}/oneocr.py JIETUBA_ONEOCR_KEY_LINE REGEX "^MODEL_KEY = b\".*\"\r?$")
if(NOT JIETUBA_ONEOCR_KEY_LINE)
    message(FATAL_ERROR "MODEL_KEY not found in ${oneocr_SOURCE_DIR}/oneocr.py")
endif()
# A Python bytes literal of printable characters reads the same as a C++ string literal.
string(REGEX REPLACE "^MODEL_KEY = b(\".*\")\r?$" "\\1" JIETUBA_ONEOCR_MODEL_KEY "${JIETUBA_ONEOCR_KEY_LINE}")
configure_file(src/ocr/oneocr_model_key.h.in ${CMAKE_BINARY_DIR}/generated/ocr/oneocr_model_key.h @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${JIETUBA_REPO_ROOT}/VERSION)
# The version resource takes four numbers: the leading numeric part, padded with zeros.
string(REGEX MATCH "^[0-9]+(\\.[0-9]+)*" JIETUBA_APP_VERSION_NUMBERS "${JIETUBA_APP_VERSION}")
string(REPLACE "." ";" JIETUBA_APP_VERSION_NUMBERS "${JIETUBA_APP_VERSION_NUMBERS}")
list(APPEND JIETUBA_APP_VERSION_NUMBERS 0 0 0 0)
list(SUBLIST JIETUBA_APP_VERSION_NUMBERS 0 4 JIETUBA_APP_VERSION_NUMBERS)
list(JOIN JIETUBA_APP_VERSION_NUMBERS "," JIETUBA_APP_VERSION_NUMBERS)
configure_file(src/app_version.h.in ${CMAKE_BINARY_DIR}/generated/app_version.h @ONLY)
target_include_directories(jietuba_lib PUBLIC ${CMAKE_BINARY_DIR}/generated)
# native/ is a C ABI over the repository's Rust libraries (../rust_libs), built by cargo as a
# static library.
set(JIETUBA_RUST_LIBS ${JIETUBA_REPO_ROOT}/rust_libs)
find_program(CARGO_EXECUTABLE cargo REQUIRED)
set(JIETUBA_NATIVE_TARGET_DIR ${CMAKE_BINARY_DIR}/native)
set(JIETUBA_NATIVE_LIB ${JIETUBA_NATIVE_TARGET_DIR}/release/${CMAKE_STATIC_LIBRARY_PREFIX}jietuba_native${CMAKE_STATIC_LIBRARY_SUFFIX})
set(JIETUBA_NATIVE_CARGO_TARGET)
# A Windows ARM64 build is cross-compiled from x64; cargo then needs the target triple.
if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "ARM64")
    set(JIETUBA_NATIVE_CARGO_TARGET --target aarch64-pc-windows-msvc)
    set(JIETUBA_NATIVE_LIB ${JIETUBA_NATIVE_TARGET_DIR}/aarch64-pc-windows-msvc/release/jietuba_native.lib)
endif()
file(GLOB_RECURSE JIETUBA_NATIVE_INPUTS CONFIGURE_DEPENDS
    native/src/*.rs native/Cargo.toml native/Cargo.lock native/*/src/*.rs native/*/Cargo.toml)
# Crate by crate: a glob over the whole of rust_libs would also walk its target directory.
foreach(crate longstitch gifrecorder video_recorder sound_mixer screen_source hdrcapture ppocr_rust pyclipboard smart_erase)
    file(GLOB_RECURSE crate_inputs CONFIGURE_DEPENDS
        ${JIETUBA_RUST_LIBS}/${crate}/src/*.rs ${JIETUBA_RUST_LIBS}/${crate}/*.toml ${JIETUBA_RUST_LIBS}/${crate}/build.rs)
    list(APPEND JIETUBA_NATIVE_INPUTS ${crate_inputs})
endforeach()
set(JIETUBA_CARGO ${CARGO_EXECUTABLE})
if(APPLE)
    # The C sources inside the crates otherwise target the SDK's own macOS version.
    set(JIETUBA_CARGO ${CMAKE_COMMAND} -E env MACOSX_DEPLOYMENT_TARGET=${CMAKE_OSX_DEPLOYMENT_TARGET} ${CARGO_EXECUTABLE})
endif()
# Passed explicitly: cargo only finds it by itself when the build directory is inside the repository.
set(JIETUBA_CARGO_CONFIG ${JIETUBA_REPO_ROOT}/.cargo/config.toml)
# PP-OCR is always built; ONNX Runtime is not linked but loaded from the PP-OCR pack at run time.
add_custom_command(OUTPUT ${JIETUBA_NATIVE_LIB}
    COMMAND ${JIETUBA_CARGO} build --release --locked ${JIETUBA_NATIVE_CARGO_TARGET}
        --manifest-path ${CMAKE_CURRENT_SOURCE_DIR}/native/Cargo.toml
        --config ${JIETUBA_CARGO_CONFIG}
        --target-dir ${JIETUBA_NATIVE_TARGET_DIR}
    DEPENDS ${JIETUBA_NATIVE_INPUTS} ${JIETUBA_CARGO_CONFIG} ${JIETUBA_RUST_LIBS}/ppocr_rust/catalog.json
    COMMENT "Building native Rust libraries"
    VERBATIM)
add_custom_target(jietuba_native DEPENDS ${JIETUBA_NATIVE_LIB})
# jietuba_lib is static and compiles without the Rust library, so only the executables linking it
# wait for cargo (below); the C++ sources build alongside it.
# With it, the Rust libraries' system dependencies (cargo --print native-static-libs).
target_link_libraries(jietuba_lib PUBLIC ${JIETUBA_NATIVE_LIB})
if(WIN32)
    target_link_libraries(jietuba_lib PUBLIC ntdll userenv ws2_32 dbghelp)
    # Media Foundation is used only by the recording workers and to list cameras; delay loading lets the app start on
    # Windows editions without the Media Feature Pack (see video/worker_pipe.cpp).
    target_link_libraries(jietuba_lib PUBLIC delayimp dcomp mf mfplat mfreadwrite mfuuid)
    target_link_options(jietuba_lib INTERFACE /DELAYLOAD:mf.dll /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll /DELAYLOAD:dcomp.dll /IGNORE:4199)
elseif(APPLE)
    target_link_libraries(jietuba_lib PUBLIC "-framework AppKit" "-framework CoreGraphics" "-framework Foundation" "-framework CoreFoundation"
        "-framework ScreenCaptureKit" "-framework Carbon" "-framework ApplicationServices" "-framework AVFoundation"
        "-framework AudioToolbox" "-framework CoreAudio"
        "-framework CoreMedia" "-framework CoreVideo" "-framework VideoToolbox" "-framework IOKit"
        "-framework ServiceManagement" "-framework UniformTypeIdentifiers" iconv objc)
endif()
if(MSVC)
    # C4828: rcc writes non-ASCII resource names into comments of generated sources.
    target_compile_options(jietuba_lib PUBLIC /utf-8 /W4 /wd4828)
    # Release also writes a PDB so crash stacks resolve to functions and lines; the
    # optimisation flags keep /DEBUG from growing the executable.
    target_compile_options(jietuba_lib PUBLIC $<$<CONFIG:Release>:/Zi>)
    target_link_options(jietuba_lib INTERFACE $<$<CONFIG:Release>:/DEBUG /OPT:REF /OPT:ICF>)
endif()

# Analysis builds; use a separate build directory (scripts/check.ps1).
# AddressSanitizer: out-of-bounds, use-after-free and null dereference reports with stacks.
option(JIETUBA_SANITIZE "Build with AddressSanitizer" OFF)
# MSVC code analysis (C6011 and related) plus clang-tidy through MSBuild; the checks come from .clang-tidy.
option(JIETUBA_ANALYZE "Run static analysis during the build" OFF)
# Debug builds only: QtTest mains run three times and report what the second run leaks (tests/leak_check.cpp).
option(JIETUBA_LEAK_CHECK "Check the tests for heap leaks" OFF)
if(JIETUBA_SANITIZE AND MSVC)
    # The vector/string annotations produce false reports across the uninstrumented Qt DLLs.
    target_compile_options(jietuba_lib PUBLIC /fsanitize=address /Zi)
    target_compile_definitions(jietuba_lib PUBLIC _DISABLE_VECTOR_ANNOTATION _DISABLE_STRING_ANNOTATION)
    target_link_options(jietuba_lib INTERFACE /INCREMENTAL:NO /DEBUG)
endif()
if(JIETUBA_ANALYZE AND MSVC)
    set_target_properties(jietuba_lib PROPERTIES
        VS_GLOBAL_RunCodeAnalysis true
        VS_GLOBAL_EnableMicrosoftCodeAnalysis true
        VS_GLOBAL_EnableClangTidyCodeAnalysis true
        VS_GLOBAL_CodeAnalysisRuleSet NativeRecommendedRules.ruleset)
endif()

# The single-file build (build.ps1 -Static) is released as the lite package, whose updater
# replaces the package's jietuba_lite.exe; build.ps1 reads the name from the cache.
option(JIETUBA_LITE_EXE "Name the exe jietuba_lite.exe, as the released lite package" OFF)
# The released full package: jietuba_pp.exe, the name its updater replaces, with the ONNX Runtime at
# JIETUBA_ORT_DLL embedded as a resource (ocr/bundled_runtime puts it into models/).
option(JIETUBA_FULL_EXE "Name the exe jietuba_pp.exe, as the released full package, and embed onnxruntime.dll" OFF)
set(JIETUBA_ORT_DLL "" CACHE FILEPATH "onnxruntime.dll to embed for JIETUBA_FULL_EXE (scripts/fetch_ort_runtime.ps1)")
set(JIETUBA_ORT_RC "")
if(JIETUBA_FULL_EXE AND JIETUBA_LITE_EXE)
    message(FATAL_ERROR "JIETUBA_LITE_EXE and JIETUBA_FULL_EXE are exclusive")
endif()
if(JIETUBA_FULL_EXE)
    if(NOT EXISTS "${JIETUBA_ORT_DLL}")
        message(FATAL_ERROR "JIETUBA_FULL_EXE needs JIETUBA_ORT_DLL: ${JIETUBA_ORT_DLL}")
    endif()
    set(JIETUBA_EXE_NAME jietuba_pp CACHE INTERNAL "")
    target_compile_definitions(jietuba_lib PUBLIC JIETUBA_FULL_VARIANT)
    file(TO_CMAKE_PATH "${JIETUBA_ORT_DLL}" JIETUBA_ORT_DLL_PATH)
    set(JIETUBA_ORT_RC "ORT_RUNTIME RCDATA \"${JIETUBA_ORT_DLL_PATH}\"")
elseif(JIETUBA_LITE_EXE)
    set(JIETUBA_EXE_NAME jietuba_lite CACHE INTERNAL "")
else()
    set(JIETUBA_EXE_NAME jietuba_cpp CACHE INTERNAL "")
endif()
# scripts/package_macos.sh: the released bundle and its program are named jietuba.
option(JIETUBA_MAC_PACKAGE "Name the macOS bundle and program jietuba" OFF)
if(APPLE AND JIETUBA_MAC_PACKAGE)
    set(JIETUBA_EXE_NAME jietuba CACHE INTERNAL "")
endif()
# The exe icon and the version resource; SignPath checks the product name and version.
# The icon is the repository's app.ico, copied next to the generated rc and qrc that embed it.
configure_file(${JIETUBA_REPO_ROOT}/app.ico ${CMAKE_BINARY_DIR}/generated/app.ico COPYONLY)
set(JIETUBA_ICON_PATH ${CMAKE_BINARY_DIR}/generated/app.ico)
set(JIETUBA_ICON_QRC ${CMAKE_BINARY_DIR}/generated/app_icon.qrc)
file(CONFIGURE OUTPUT ${JIETUBA_ICON_QRC} CONTENT "<RCC><qresource prefix=\"/\"><file alias=\"app.ico\">app.ico</file></qresource></RCC>\n")
set(JIETUBA_APP_RC)
if(WIN32)
    set(JIETUBA_APP_RC ${CMAKE_BINARY_DIR}/generated/app.rc)
    configure_file(resources/app.rc.in ${JIETUBA_APP_RC} @ONLY)
endif()
qt_add_executable(jietuba_cpp WIN32 MACOSX_BUNDLE src/main.cpp ${JIETUBA_ICON_QRC} ${JIETUBA_APP_RC})
if(APPLE)
    set_target_properties(jietuba_cpp PROPERTIES MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/resources/Info.plist.in)
    # The bundle's icon and the localized permission texts; scripts/package_macos.sh adds the rest.
    target_sources(jietuba_cpp PRIVATE resources/macos/AppIcon.icns)
    set_source_files_properties(resources/macos/AppIcon.icns PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    foreach(language en zh-Hans zh-Hant ja ko ru)
        set(strings resources/macos/${language}.lproj/InfoPlist.strings)
        target_sources(jietuba_cpp PRIVATE ${strings})
        set_source_files_properties(${strings} PROPERTIES MACOSX_PACKAGE_LOCATION Resources/${language}.lproj)
    endforeach()
    # The Dock and menu bar pictures (main_app.cpp).
    qt_add_resources(jietuba_lib "jietuba_mac_resources" PREFIX "/" BASE resources
        FILES resources/macos/appicon.svg resources/macos/menubar.svg)
endif()
# The identity in the manifest Qt generates for the exe.
set_target_properties(jietuba_cpp PROPERTIES AUTORCC ON OUTPUT_NAME ${JIETUBA_EXE_NAME} QT_WINDOWS_APP_PROJECT_IDENTIFIER jietuba)
if(JIETUBA_FULL_EXE)
    set_source_files_properties(${CMAKE_BINARY_DIR}/generated/app.rc PROPERTIES OBJECT_DEPENDS "${JIETUBA_ORT_DLL}")
endif()
target_link_libraries(jietuba_cpp PRIVATE jietuba_lib)
add_dependencies(jietuba_cpp jietuba_native)
# One-click updates need the updater helper from rust_libs inside the exe, copied out to run (see
# core/updater_process). build.ps1 turns it on for the single-file lite build only.
option(JIETUBA_UPDATES "Bundle the updater helper and offer one-click updates" OFF)
if(JIETUBA_UPDATES AND APPLE)
    # The bundle carries the helper in Contents/Helpers, where it runs from (see core/updater_process).
    set(JIETUBA_UPDATER_EXE ${CMAKE_BINARY_DIR}/updater/release/jietuba_updater)
    file(GLOB_RECURSE JIETUBA_UPDATER_INPUTS CONFIGURE_DEPENDS
        ${JIETUBA_RUST_LIBS}/updater/src/* ${JIETUBA_RUST_LIBS}/updater/Cargo.toml ${JIETUBA_RUST_LIBS}/updater/build.rs)
    add_custom_command(OUTPUT ${JIETUBA_UPDATER_EXE}
        COMMAND ${JIETUBA_CARGO} build --release --locked -p jietuba-updater
            --manifest-path ${JIETUBA_RUST_LIBS}/Cargo.toml --target-dir ${CMAKE_BINARY_DIR}/updater
        DEPENDS ${JIETUBA_UPDATER_INPUTS} ${JIETUBA_RUST_LIBS}/Cargo.lock
        COMMENT "Building the updater helper"
        VERBATIM)
    add_custom_target(jietuba_updater_helper DEPENDS ${JIETUBA_UPDATER_EXE})
    add_dependencies(jietuba_cpp jietuba_updater_helper)
    # A changed helper relinks the program, which copies it in again.
    set_property(TARGET jietuba_cpp APPEND PROPERTY LINK_DEPENDS ${JIETUBA_UPDATER_EXE})
    add_custom_command(TARGET jietuba_cpp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_BUNDLE_CONTENT_DIR:jietuba_cpp>/Helpers
        COMMAND ${CMAKE_COMMAND} -E copy ${JIETUBA_UPDATER_EXE} $<TARGET_BUNDLE_CONTENT_DIR:jietuba_cpp>/Helpers/jietuba_updater
        VERBATIM)
elseif(JIETUBA_UPDATES)
    set(JIETUBA_UPDATER_TARGET_DIR ${CMAKE_BINARY_DIR}/updater)
    set(JIETUBA_UPDATER_EXE ${JIETUBA_UPDATER_TARGET_DIR}/updater/jietuba_updater.exe)
    if(JIETUBA_NATIVE_CARGO_TARGET)
        set(JIETUBA_UPDATER_EXE ${JIETUBA_UPDATER_TARGET_DIR}/aarch64-pc-windows-msvc/updater/jietuba_updater.exe)
    endif()
    file(GLOB_RECURSE JIETUBA_UPDATER_INPUTS CONFIGURE_DEPENDS
        ${JIETUBA_RUST_LIBS}/updater/src/* ${JIETUBA_RUST_LIBS}/updater/Cargo.toml ${JIETUBA_RUST_LIBS}/updater/build.rs
        ${JIETUBA_RUST_LIBS}/updater/release_keys.txt)
    # A static CRT, so the copy runs on its own.
    add_custom_command(OUTPUT ${JIETUBA_UPDATER_EXE}
        COMMAND ${CARGO_EXECUTABLE} rustc --profile updater --locked -p jietuba-updater --bin jietuba_updater ${JIETUBA_NATIVE_CARGO_TARGET}
            --manifest-path ${JIETUBA_RUST_LIBS}/Cargo.toml
            --target-dir ${JIETUBA_UPDATER_TARGET_DIR} -- -C target-feature=+crt-static
        DEPENDS ${JIETUBA_UPDATER_INPUTS} ${JIETUBA_RUST_LIBS}/Cargo.toml ${JIETUBA_RUST_LIBS}/Cargo.lock
        COMMENT "Building the updater helper"
        VERBATIM)
    get_filename_component(JIETUBA_UPDATER_DIR ${JIETUBA_UPDATER_EXE} DIRECTORY)
    qt_add_resources(jietuba_cpp jietuba_updater PREFIX /updater BASE ${JIETUBA_UPDATER_DIR} FILES ${JIETUBA_UPDATER_EXE})
endif()

if(WIN32)
    # The packaged build's Explorer command (a COM DLL with a static runtime, no Qt).
    add_subdirectory(explorer_command)
endif()

include(CTest)
if(BUILD_TESTING)
    # QtTest output never reaches ctest's pipe; each test also writes its report here, read by
    # scripts/show_failed_tests.ps1, so a failure that does not recur on a rerun is still reported.
    set(JIETUBA_TEST_REPORTS ${CMAKE_BINARY_DIR}/test_reports)
    file(MAKE_DIRECTORY ${JIETUBA_TEST_REPORTS})
    # Network only for the local server in the HTTP tests; the application uses WinHTTP.
    find_package(Qt6 REQUIRED COMPONENTS Test Network)
    qt_add_executable(jietuba_core_tests tests/test_core.cpp)
    target_link_libraries(jietuba_core_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_core_tests PRIVATE JIETUBA_CORE_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/core.json")
    add_test(NAME python_core_parity COMMAND jietuba_core_tests -o ${JIETUBA_TEST_REPORTS}/python_core_parity.txt,txt)
    set_tests_properties(python_core_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_translation_tests tests/test_translation.cpp)
    target_link_libraries(jietuba_translation_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_translation_tests PRIVATE JIETUBA_TRANSLATION_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/translation.json")
    add_test(NAME python_translation_parity COMMAND jietuba_translation_tests -o ${JIETUBA_TEST_REPORTS}/python_translation_parity.txt,txt)
    set_tests_properties(python_translation_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_translation_overlay_tests tests/test_translation_overlay.cpp)
    target_link_libraries(jietuba_translation_overlay_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME translation_overlay COMMAND jietuba_translation_overlay_tests -o ${JIETUBA_TEST_REPORTS}/translation_overlay.txt,txt)
    set_tests_properties(translation_overlay PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_line_grouping_tests tests/test_line_grouping.cpp)
    target_link_libraries(jietuba_line_grouping_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME line_grouping COMMAND jietuba_line_grouping_tests -o ${JIETUBA_TEST_REPORTS}/line_grouping.txt,txt)
    set_tests_properties(line_grouping PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # Training and evaluation data for the paragraph model (scripts/paragraph_model).
    qt_add_executable(jietuba_paragraph_tool scripts/paragraph_model/paragraph_tool.cpp)
    target_link_libraries(jietuba_paragraph_tool PRIVATE jietuba_lib)
    # Training and evaluation data for the table models (scripts/table_model).
    qt_add_executable(jietuba_table_tool scripts/table_model/table_tool.cpp)
    target_link_libraries(jietuba_table_tool PRIVATE jietuba_lib)
    # Development-only design gallery (scripts/ui_gallery): not installed, and release builds have no tests.
    qt_add_executable(jietuba_ui_gallery WIN32 scripts/ui_gallery/main.cpp scripts/ui_gallery/gallery_window.cpp scripts/ui_gallery/gallery_window.h)
    target_include_directories(jietuba_ui_gallery PRIVATE scripts/ui_gallery)
    target_link_libraries(jietuba_ui_gallery PRIVATE jietuba_lib)
    qt_add_executable(jietuba_paragraph_translator_tests tests/test_paragraph_translator.cpp)
    target_link_libraries(jietuba_paragraph_translator_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME paragraph_translator COMMAND jietuba_paragraph_translator_tests -o ${JIETUBA_TEST_REPORTS}/paragraph_translator.txt,txt)
    set_tests_properties(paragraph_translator PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # The gallery sources are built into the test, not into jietuba_lib.
    qt_add_executable(jietuba_ui_gallery_tests tests/test_ui_gallery.cpp scripts/ui_gallery/gallery_window.cpp scripts/ui_gallery/gallery_window.h)
    target_include_directories(jietuba_ui_gallery_tests PRIVATE scripts/ui_gallery)
    target_link_libraries(jietuba_ui_gallery_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME ui_gallery COMMAND jietuba_ui_gallery_tests -o ${JIETUBA_TEST_REPORTS}/ui_gallery.txt,txt)
    set_tests_properties(ui_gallery PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_style_literals_tests tests/test_style_literals.cpp)
    target_link_libraries(jietuba_style_literals_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_style_literals_tests PRIVATE JIETUBA_STYLE_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src"
        JIETUBA_STYLE_BASELINE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/style_literals_baseline.txt")
    add_test(NAME style_literals COMMAND jietuba_style_literals_tests -o ${JIETUBA_TEST_REPORTS}/style_literals.txt,txt)
    set_tests_properties(style_literals PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_include_layers_tests tests/test_include_layers.cpp)
    target_link_libraries(jietuba_include_layers_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_include_layers_tests PRIVATE JIETUBA_LAYERS_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/src"
        JIETUBA_LAYERS_BASELINE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/include_layers_baseline.txt")
    add_test(NAME include_layers COMMAND jietuba_include_layers_tests -o ${JIETUBA_TEST_REPORTS}/include_layers.txt,txt)
    set_tests_properties(include_layers PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_barcode_tests tests/test_barcode.cpp)
    target_link_libraries(jietuba_barcode_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_barcode_tests PRIVATE JIETUBA_BARCODE_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_test(NAME python_barcode_parity COMMAND jietuba_barcode_tests -o ${JIETUBA_TEST_REPORTS}/python_barcode_parity.txt,txt)
    set_tests_properties(python_barcode_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_text_recognition_tests tests/test_text_recognition.cpp)
    target_link_libraries(jietuba_text_recognition_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME text_recognition_layout COMMAND jietuba_text_recognition_tests -o ${JIETUBA_TEST_REPORTS}/text_recognition_layout.txt,txt)
    set_tests_properties(text_recognition_layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_text_table_tests tests/test_text_table.cpp)
    target_link_libraries(jietuba_text_table_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME text_table COMMAND jietuba_text_table_tests -o ${JIETUBA_TEST_REPORTS}/text_table.txt,txt)
    set_tests_properties(text_table PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_result_export_tests tests/test_result_export.cpp)
    target_link_libraries(jietuba_result_export_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME result_export COMMAND jietuba_result_export_tests -o ${JIETUBA_TEST_REPORTS}/result_export.txt,txt)
    set_tests_properties(result_export PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_input_engine_tests tests/test_input_engine.cpp)
    target_link_libraries(jietuba_input_engine_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME input_engine COMMAND jietuba_input_engine_tests -o ${JIETUBA_TEST_REPORTS}/input_engine.txt,txt)
    set_tests_properties(input_engine PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_gif_playback_tests tests/test_gif_playback.cpp)
    target_link_libraries(jietuba_gif_playback_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME gif_playback COMMAND jietuba_gif_playback_tests -o ${JIETUBA_TEST_REPORTS}/gif_playback.txt,txt)
    set_tests_properties(gif_playback PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_recording_session_tests tests/test_recording_session.cpp)
    target_link_libraries(jietuba_recording_session_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME recording_session COMMAND jietuba_recording_session_tests -o ${JIETUBA_TEST_REPORTS}/recording_session.txt,txt)
    set_tests_properties(recording_session PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_key_display_tests tests/test_key_display.cpp)
    target_link_libraries(jietuba_key_display_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME key_display COMMAND jietuba_key_display_tests -o ${JIETUBA_TEST_REPORTS}/key_display.txt,txt)
    set_tests_properties(key_display PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # The recording toolbar without recording anything; no microphone is opened.
    qt_add_executable(jietuba_record_toolbar_tests tests/test_record_toolbar.cpp)
    target_link_libraries(jietuba_record_toolbar_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME record_toolbar COMMAND jietuba_record_toolbar_tests -o ${JIETUBA_TEST_REPORTS}/record_toolbar.txt,txt)
    set_tests_properties(record_toolbar PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # A video file stands in for the camera; the worker process that reads it is real.
    qt_add_executable(jietuba_camera_tests tests/test_camera.cpp)
    target_link_libraries(jietuba_camera_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_camera_tests PRIVATE JIETUBA_APP_PATH="$<TARGET_FILE:jietuba_cpp>")
    add_dependencies(jietuba_camera_tests jietuba_cpp)
    if(APPLE)
        target_sources(jietuba_camera_tests PRIVATE tests/mac_test_video.mm)
        set_source_files_properties(tests/mac_test_video.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
        # Shows windows, switches the keyboard layout and types.
        qt_add_executable(jietuba_mac_desktop_tests tests/test_mac_desktop.mm tests/mac_test_video.mm)
        set_source_files_properties(tests/test_mac_desktop.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
        target_link_libraries(jietuba_mac_desktop_tests PRIVATE jietuba_lib Qt6::Test)
        target_compile_definitions(jietuba_mac_desktop_tests PRIVATE JIETUBA_APP_PATH="$<TARGET_FILE:jietuba_cpp>")
        add_dependencies(jietuba_mac_desktop_tests jietuba_cpp)
        add_test(NAME mac_desktop COMMAND jietuba_mac_desktop_tests -o ${JIETUBA_TEST_REPORTS}/mac_desktop.txt,txt)
        add_test(NAME record_toolbar_desktop COMMAND jietuba_record_toolbar_tests -o ${JIETUBA_TEST_REPORTS}/record_toolbar_desktop.txt,txt -platform cocoa
                 theVolumeLineFitsEveryLanguage theNoticeAboutAdministratorProgramsFitsEveryLanguage)
        # The system's player needs the event loop of the real platform.
        qt_add_executable(jietuba_video_playback_tests tests/test_video_playback.cpp tests/mac_test_video.mm)
        target_link_libraries(jietuba_video_playback_tests PRIVATE jietuba_lib Qt6::Test)
        target_compile_definitions(jietuba_video_playback_tests PRIVATE JIETUBA_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        add_test(NAME video_playback COMMAND jietuba_video_playback_tests -o ${JIETUBA_TEST_REPORTS}/video_playback.txt,txt)
        set_tests_properties(mac_desktop record_toolbar_desktop video_playback PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=cocoa" RUN_SERIAL ON)
    endif()
    add_test(NAME camera COMMAND jietuba_camera_tests -o ${JIETUBA_TEST_REPORTS}/camera.txt,txt)
    set_tests_properties(camera PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_stitch_tests tests/test_stitch.cpp)
    target_link_libraries(jietuba_stitch_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_stitch_tests PRIVATE JIETUBA_STITCH_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_test(NAME python_stitch_parity COMMAND jietuba_stitch_tests -o ${JIETUBA_TEST_REPORTS}/python_stitch_parity.txt,txt)
    set_tests_properties(python_stitch_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_collage_layout_tests tests/test_collage_layout.cpp)
    target_link_libraries(jietuba_collage_layout_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME collage_layout COMMAND jietuba_collage_layout_tests -o ${JIETUBA_TEST_REPORTS}/collage_layout.txt,txt)
    set_tests_properties(collage_layout PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_collage_document_tests tests/test_collage_document.cpp)
    target_link_libraries(jietuba_collage_document_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME collage_document COMMAND jietuba_collage_document_tests -o ${JIETUBA_TEST_REPORTS}/collage_document.txt,txt)
    set_tests_properties(collage_document PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_collage_compose_tests tests/test_collage_compose.cpp)
    target_link_libraries(jietuba_collage_compose_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME collage_compose COMMAND jietuba_collage_compose_tests -o ${JIETUBA_TEST_REPORTS}/collage_compose.txt,txt)
    set_tests_properties(collage_compose PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_collage_import_tests tests/test_collage_import.cpp)
    target_link_libraries(jietuba_collage_import_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME collage_import COMMAND jietuba_collage_import_tests -o ${JIETUBA_TEST_REPORTS}/collage_import.txt,txt)
    set_tests_properties(collage_import PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_collage_window_tests tests/test_collage_window.cpp)
    target_link_libraries(jietuba_collage_window_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME collage_window COMMAND jietuba_collage_window_tests -o ${JIETUBA_TEST_REPORTS}/collage_window.txt,txt)
    set_tests_properties(collage_window PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Text fit needs real fonts, which the offscreen platform does not have.
        add_test(NAME collage_window_desktop COMMAND jietuba_collage_window_tests -o ${JIETUBA_TEST_REPORTS}/collage_window_desktop.txt,txt -platform windows
                 theWindowFitsEveryLanguageAtEveryWindowScale theCardsFitEveryLanguageAtEveryWindowScale theNewLayoutFitsEveryLanguageAtEveryWindowScale
                 theToolSettingsFitEveryLanguageAtEveryPanelScale)
        set_tests_properties(collage_window_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_collage_free_tests tests/test_collage_free.cpp)
    target_link_libraries(jietuba_collage_free_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME collage_free COMMAND jietuba_collage_free_tests -o ${JIETUBA_TEST_REPORTS}/collage_free.txt,txt)
    set_tests_properties(collage_free PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_collage_edit_tests tests/test_collage_edit.cpp)
    target_link_libraries(jietuba_collage_edit_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME collage_edit COMMAND jietuba_collage_edit_tests -o ${JIETUBA_TEST_REPORTS}/collage_edit.txt,txt)
    set_tests_properties(collage_edit PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_collage_canvas_tests tests/test_collage_canvas.cpp)
    target_link_libraries(jietuba_collage_canvas_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME collage_canvas COMMAND jietuba_collage_canvas_tests -o ${JIETUBA_TEST_REPORTS}/collage_canvas.txt,txt)
    set_tests_properties(collage_canvas PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_smart_erase_tests tests/test_smart_erase.cpp)
    target_link_libraries(jietuba_smart_erase_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME smart_erase COMMAND jietuba_smart_erase_tests -o ${JIETUBA_TEST_REPORTS}/smart_erase.txt,txt)
    set_tests_properties(smart_erase PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Real desktop capture; skips where no HDR session can be built.
        qt_add_executable(jietuba_hdr_capture_tests tests/test_hdr_capture.cpp)
        target_link_libraries(jietuba_hdr_capture_tests PRIVATE jietuba_lib Qt6::Test)
        add_test(NAME hdr_capture_desktop COMMAND jietuba_hdr_capture_tests -o ${JIETUBA_TEST_REPORTS}/hdr_capture_desktop.txt,txt -platform windows)
        set_tests_properties(hdr_capture_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    if(WIN32)
        # Recording windows and the real MP4 worker process; needs a desktop.
        qt_add_executable(jietuba_gif_tests tests/test_gif.cpp)
        target_link_libraries(jietuba_gif_tests PRIVATE jietuba_lib Qt6::Test)
        target_compile_definitions(jietuba_gif_tests PRIVATE JIETUBA_APP_PATH="$<TARGET_FILE:jietuba_cpp>")
        add_dependencies(jietuba_gif_tests jietuba_cpp)
        add_test(NAME gif_recording_desktop COMMAND jietuba_gif_tests -o ${JIETUBA_TEST_REPORTS}/gif_recording_desktop.txt,txt -platform windows)
        set_tests_properties(gif_recording_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        add_test(NAME record_toolbar_desktop COMMAND jietuba_record_toolbar_tests -o ${JIETUBA_TEST_REPORTS}/record_toolbar_desktop.txt,txt -platform windows
                 theVolumeLineFitsEveryLanguage theNoticeAboutAdministratorProgramsFitsEveryLanguage)
        set_tests_properties(record_toolbar_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # Playback and export of a recorded MP4 through the real worker process; only the
        # composed picture needs a desktop.
        qt_add_executable(jietuba_video_playback_tests tests/test_video_playback.cpp)
        target_link_libraries(jietuba_video_playback_tests PRIVATE jietuba_lib Qt6::Test)
        target_compile_definitions(jietuba_video_playback_tests PRIVATE JIETUBA_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        add_test(NAME video_playback COMMAND jietuba_video_playback_tests -o ${JIETUBA_TEST_REPORTS}/video_playback.txt,txt)
        set_tests_properties(video_playback PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        add_test(NAME video_surface_desktop COMMAND jietuba_video_playback_tests -o ${JIETUBA_TEST_REPORTS}/video_surface_desktop.txt,txt -platform windows
                 thePictureShowsInTheWindowAndFollowsItsSize)
        set_tests_properties(video_surface_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # The application object with its tray, hotkeys and capture on the real desktop.
        qt_add_executable(jietuba_main_app_tests tests/test_main_app.cpp ${JIETUBA_ICON_QRC})
        set_target_properties(jietuba_main_app_tests PROPERTIES AUTORCC ON)
        target_link_libraries(jietuba_main_app_tests PRIVATE jietuba_lib Qt6::Test)
        target_compile_definitions(jietuba_main_app_tests PRIVATE JIETUBA_BARCODE_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
        add_test(NAME main_app_desktop COMMAND jietuba_main_app_tests -o ${JIETUBA_TEST_REPORTS}/main_app_desktop.txt,txt -platform windows)
        set_tests_properties(main_app_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # The application object started for one capture; it reads the real screen but shows nothing on it.
        qt_add_executable(jietuba_capture_once_tests tests/test_capture_once.cpp ${JIETUBA_ICON_QRC})
        set_target_properties(jietuba_capture_once_tests PROPERTIES AUTORCC ON)
        target_link_libraries(jietuba_capture_once_tests PRIVATE jietuba_lib Qt6::Test)
        add_test(NAME capture_once COMMAND jietuba_capture_once_tests -o ${JIETUBA_TEST_REPORTS}/capture_once.txt,txt)
        set_tests_properties(capture_once PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        # Long screenshots of a page window on the real screen.
        qt_add_executable(jietuba_scroll_capture_tests tests/test_scroll_capture.cpp)
        target_link_libraries(jietuba_scroll_capture_tests PRIVATE jietuba_lib Qt6::Test)
        add_test(NAME scroll_capture_desktop COMMAND jietuba_scroll_capture_tests -o ${JIETUBA_TEST_REPORTS}/scroll_capture_desktop.txt,txt -platform windows)
        set_tests_properties(scroll_capture_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # Window, control and pointer lookup for smart selection, on real windows.
        qt_add_executable(jietuba_capture_finder_tests tests/test_capture_finders.cpp)
        target_link_libraries(jietuba_capture_finder_tests PRIVATE jietuba_lib Qt6::Test)
        add_test(NAME capture_finders_desktop COMMAND jietuba_capture_finder_tests -o ${JIETUBA_TEST_REPORTS}/capture_finders_desktop.txt,txt -platform windows)
        set_tests_properties(capture_finders_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # System hotkeys, side buttons and hook combinations through real input.
        qt_add_executable(jietuba_shortcut_manager_tests tests/test_shortcut_manager.cpp)
        target_link_libraries(jietuba_shortcut_manager_tests PRIVATE jietuba_lib Qt6::Test)
        add_test(NAME shortcut_manager_desktop COMMAND jietuba_shortcut_manager_tests -o ${JIETUBA_TEST_REPORTS}/shortcut_manager_desktop.txt,txt -platform windows)
        set_tests_properties(shortcut_manager_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # The input hook thread on the real desktop, driven by injected input.
        qt_add_executable(jietuba_input_hooks_tests tests/test_input_hooks.cpp)
        target_link_libraries(jietuba_input_hooks_tests PRIVATE jietuba_lib Qt6::Test)
        add_test(NAME input_hooks_desktop COMMAND jietuba_input_hooks_tests -o ${JIETUBA_TEST_REPORTS}/input_hooks_desktop.txt,txt -platform windows)
        set_tests_properties(input_hooks_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # Process, registry and window helpers, crash logs and the single-instance rule.
        qt_add_executable(jietuba_platform_tests tests/test_platform.cpp)
        target_link_libraries(jietuba_platform_tests PRIVATE jietuba_lib Qt6::Test)
        add_test(NAME platform_desktop COMMAND jietuba_platform_tests -o ${JIETUBA_TEST_REPORTS}/platform_desktop.txt,txt -platform windows)
        set_tests_properties(platform_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # Smart selection snapping to real windows and controls in a full-screen capture.
        qt_add_executable(jietuba_smart_selection_tests tests/test_smart_selection.cpp)
        target_link_libraries(jietuba_smart_selection_tests PRIVATE jietuba_lib Qt6::Test)
        add_test(NAME smart_selection_desktop COMMAND jietuba_smart_selection_tests -o ${JIETUBA_TEST_REPORTS}/smart_selection_desktop.txt,txt -platform windows)
        set_tests_properties(smart_selection_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_clipboard_tests tests/test_clipboard.cpp)
    target_link_libraries(jietuba_clipboard_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_clipboard_tests PRIVATE JIETUBA_CLIPBOARD_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/clipboard.json")
    add_test(NAME python_clipboard_parity COMMAND jietuba_clipboard_tests -o ${JIETUBA_TEST_REPORTS}/python_clipboard_parity.txt,txt)
    set_tests_properties(python_clipboard_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_clipboard_ui_tests tests/test_clipboard_ui.cpp)
    target_link_libraries(jietuba_clipboard_ui_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME clipboard_ui COMMAND jietuba_clipboard_ui_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_ui.txt,txt)
    set_tests_properties(clipboard_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Drawing color emoji needs real fonts.
        add_test(NAME clipboard_ui_desktop COMMAND jietuba_clipboard_ui_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_ui_desktop.txt,txt -platform windows
                 squareEmojiAreDrawnWhole)
        set_tests_properties(clipboard_ui_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_clipboard_controller_tests tests/test_clipboard_controller.cpp)
    target_link_libraries(jietuba_clipboard_controller_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME clipboard_controller COMMAND jietuba_clipboard_controller_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_controller.txt,txt)
    set_tests_properties(clipboard_controller PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_clipboard_selection_tests tests/test_clipboard_selection.cpp)
    target_link_libraries(jietuba_clipboard_selection_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME clipboard_selection COMMAND jietuba_clipboard_selection_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_selection.txt,txt)
    set_tests_properties(clipboard_selection PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_clipboard_window_tests tests/test_clipboard_window.cpp)
    target_link_libraries(jietuba_clipboard_window_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME clipboard_window COMMAND jietuba_clipboard_window_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_window.txt,txt)
    set_tests_properties(clipboard_window PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Text fit needs real fonts, and confirmation stacking needs native windows.
        add_test(NAME clipboard_window_desktop COMMAND jietuba_clipboard_window_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_window_desktop.txt,txt -platform windows
                 theSelectionBarFitsEveryLanguageInTheNarrowestWindow theFilterBarFitsEveryLanguageInTheNarrowestWindow
                 theQuickEditButtonsFitEveryLanguage theGearPanelFitsEveryLanguage
                 theClearConfirmationStaysAboveTheClipboardWindow withDontTakeFocusTheProgramInFrontKeepsTheFocus
                 leavingTheWindowWithoutFocusFollowsCloseWhenClickingOutside typingIntoAFieldGivesTheWindowTheFocus)
        set_tests_properties(clipboard_window_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_clipboard_manage_tests tests/test_clipboard_manage.cpp)
    target_link_libraries(jietuba_clipboard_manage_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME clipboard_manage COMMAND jietuba_clipboard_manage_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_manage.txt,txt)
    set_tests_properties(clipboard_manage PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Whether the texts fit needs real fonts.
        add_test(NAME clipboard_manage_desktop COMMAND jietuba_clipboard_manage_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_manage_desktop.txt,txt -platform windows theButtonsFitEveryLanguageInTheNarrowestWindow theDeleteGroupDialogFitsEveryLanguage)
        set_tests_properties(clipboard_manage_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_clipboard_backend_tests tests/test_clipboard_backend.cpp)
    target_link_libraries(jietuba_clipboard_backend_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME clipboard_backend COMMAND jietuba_clipboard_backend_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_backend.txt,txt)
    set_tests_properties(clipboard_backend PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # The default offscreen screen is too small for an enlarged preview.
    add_test(NAME clipboard_backend_4k COMMAND jietuba_clipboard_backend_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_backend_4k.txt,txt
             -platform offscreen:configfile=tests/fixtures/screen_4k.json aLargerPreviewSizeEnlargesEveryPicture)
    set_tests_properties(clipboard_backend_4k PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    qt_add_executable(jietuba_clipboard_widgets_tests tests/test_clipboard_widgets.cpp)
    target_link_libraries(jietuba_clipboard_widgets_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME clipboard_widgets COMMAND jietuba_clipboard_widgets_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_widgets.txt,txt)
    set_tests_properties(clipboard_widgets PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # A 3840 x 2160 screen at 200%. The path is relative: a drive letter's colon would end the platform's argument.
    add_test(NAME clipboard_widgets_4k COMMAND jietuba_clipboard_widgets_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_widgets_4k.txt,txt
             -platform offscreen:configfile=tests/fixtures/screen_4k.json
             thePreviewPictureGrowsWithTheScaleAndTheScreen panelMenusFollowTheScaleButStayAsLargeAsTheSystems)
    set_tests_properties(clipboard_widgets_4k PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}")
    qt_add_executable(jietuba_clipboard_drag_tests tests/test_clipboard_drag.cpp)
    target_link_libraries(jietuba_clipboard_drag_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME clipboard_drag COMMAND jietuba_clipboard_drag_tests -o ${JIETUBA_TEST_REPORTS}/clipboard_drag.txt,txt)
    set_tests_properties(clipboard_drag PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Drops go through the shell's drag and drop objects.
        qt_add_executable(jietuba_drag_out_tests tests/test_drag_out.cpp)
        target_link_libraries(jietuba_drag_out_tests PRIVATE jietuba_lib Qt6::Test)
        add_test(NAME drag_out COMMAND jietuba_drag_out_tests -o ${JIETUBA_TEST_REPORTS}/drag_out.txt,txt)
        set_tests_properties(drag_out PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    # The motion tests step animations by a fixed amount (fixed_animation_steps.h), a switch in a private
    # header.
    find_package(Qt6 QUIET COMPONENTS CorePrivate)
    qt_add_executable(jietuba_motion_tests tests/test_motion.cpp)
    target_link_libraries(jietuba_motion_tests PRIVATE jietuba_lib Qt6::Test Qt6::CorePrivate)
    add_test(NAME motion COMMAND jietuba_motion_tests -o ${JIETUBA_TEST_REPORTS}/motion.txt,txt)
    set_tests_properties(motion PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_settings_window_tests tests/test_settings_window.cpp)
    target_link_libraries(jietuba_settings_window_tests PRIVATE jietuba_lib Qt6::Test Qt6::Network)
    add_test(NAME settings_window COMMAND jietuba_settings_window_tests -o ${JIETUBA_TEST_REPORTS}/settings_window.txt,txt)
    set_tests_properties(settings_window PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Whether texts fit needs real fonts.
        add_test(NAME settings_window_desktop COMMAND jietuba_settings_window_tests -o ${JIETUBA_TEST_REPORTS}/settings_window_desktop.txt,txt -platform windows
                 readAloudGroupFitsEveryLanguageInTheNarrowestWindow everyPageFitsEveryLanguageAtTheMinimumWidth translationApiTabFitsEveryLanguageAtTheMinimumWidth
                 wizardMouseGridFitsEveryLanguage wizardFinishPageFitsEveryLanguage
                 longScreenshotMousePageFitsEveryLanguage savingPageFitsEveryLanguageInTheNarrowestWindow choiceCardsFitEveryLanguage explorerMenuCardFitsEveryLanguageAtEveryScale
                 settingsStyleDialogsFitEveryLanguage autostartCardFitsEveryLanguage theEngineStatusDotIsCentredOnItsText
                 globalHotkeyRowsAndDialogFitEveryLanguage smartSelectionExclusionFitsEveryLanguage
                 fullScreenCaptureActionFitsEveryLanguageAtEveryScale dropdownsShowEachEntryWholeInEveryLanguage)
        set_tests_properties(settings_window_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        add_test(NAME settings_nav_desktop COMMAND jietuba_settings_window_tests -o ${JIETUBA_TEST_REPORTS}/settings_nav_desktop.txt,txt -platform windows
                 navigationFitsEveryLanguageAtEveryScale)
        set_tests_properties(settings_nav_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        add_test(NAME upload_desktop COMMAND jietuba_settings_window_tests -o ${JIETUBA_TEST_REPORTS}/upload_desktop.txt,txt -platform windows
                 uploadGroupAndDialogFitEveryLanguage)
        set_tests_properties(upload_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    # Explorer's right-click entry: command line, hand-over to the running instance, registry verbs
    # under a throwaway key, the packaged build's preference file.
    qt_add_executable(jietuba_explorer_menu_tests tests/test_explorer_menu.cpp)
    target_link_libraries(jietuba_explorer_menu_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME explorer_menu COMMAND jietuba_explorer_menu_tests -o ${JIETUBA_TEST_REPORTS}/explorer_menu.txt,txt)
    set_tests_properties(explorer_menu PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_data_folder_tests tests/test_data_folder.cpp)
    target_link_libraries(jietuba_data_folder_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME data_folder COMMAND jietuba_data_folder_tests -o ${JIETUBA_TEST_REPORTS}/data_folder.txt,txt)
    set_tests_properties(data_folder PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_canvas_view_tests tests/test_canvas_view.cpp)
    target_link_libraries(jietuba_canvas_view_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME canvas_view COMMAND jietuba_canvas_view_tests -o ${JIETUBA_TEST_REPORTS}/canvas_view.txt,txt)
    set_tests_properties(canvas_view PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_canvas_items_tests tests/test_canvas_items.cpp)
    target_link_libraries(jietuba_canvas_items_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME canvas_items COMMAND jietuba_canvas_items_tests -o ${JIETUBA_TEST_REPORTS}/canvas_items.txt,txt)
    set_tests_properties(canvas_items PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_screenshot_window_tests tests/test_screenshot_window.cpp)
    qt_add_executable(jietuba_msaa_tests tests/test_msaa_element_finder.cpp)
    target_link_libraries(jietuba_msaa_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_msaa_tests PRIVATE JIETUBA_MSAA_FIXTURE="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/msaa.json")
    add_test(NAME msaa_elements COMMAND jietuba_msaa_tests -o ${JIETUBA_TEST_REPORTS}/msaa_elements.txt,txt)
    set_tests_properties(msaa_elements PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    target_link_libraries(jietuba_screenshot_window_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME screenshot_window COMMAND jietuba_screenshot_window_tests -o ${JIETUBA_TEST_REPORTS}/screenshot_window.txt,txt)
    set_tests_properties(screenshot_window PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_permission_guide_tests tests/test_permission_guide.cpp)
    target_link_libraries(jietuba_permission_guide_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME permission_guide COMMAND jietuba_permission_guide_tests -o ${JIETUBA_TEST_REPORTS}/permission_guide.txt,txt)
    set_tests_properties(permission_guide PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        add_test(NAME permission_guide_desktop COMMAND jietuba_permission_guide_tests -o ${JIETUBA_TEST_REPORTS}/permission_guide_desktop.txt,txt -platform windows
                 everyButtonFitsInEveryLanguage theWizardPageFitsInEveryLanguage)
        set_tests_properties(permission_guide_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_translation_ui_tests tests/test_translation_ui.cpp)
    target_link_libraries(jietuba_translation_ui_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME translation_ui COMMAND jietuba_translation_ui_tests -o ${JIETUBA_TEST_REPORTS}/translation_ui.txt,txt)
    set_tests_properties(translation_ui PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Whether the texts of the translation window and popup fit needs real fonts.
        add_test(NAME translation_ui_desktop COMMAND jietuba_translation_ui_tests -o ${JIETUBA_TEST_REPORTS}/translation_ui_desktop.txt,txt -platform windows theTranslationWindowsFitEveryLanguage)
        set_tests_properties(translation_ui_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_translation_speech_tests tests/test_translation_speech.cpp)
    target_link_libraries(jietuba_translation_speech_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_translation_speech_tests PRIVATE JIETUBA_TRANSLATION_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/translation.json")
    add_test(NAME translation_speech COMMAND jietuba_translation_speech_tests -o ${JIETUBA_TEST_REPORTS}/translation_speech.txt,txt)
    set_tests_properties(translation_speech PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_result_windows_tests tests/test_result_windows.cpp)
    target_link_libraries(jietuba_result_windows_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_result_windows_tests PRIVATE JIETUBA_BARCODE_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_test(NAME result_windows COMMAND jietuba_result_windows_tests -o ${JIETUBA_TEST_REPORTS}/result_windows.txt,txt)
    set_tests_properties(result_windows PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Whether the result window's labels fit needs real fonts.
        add_test(NAME result_windows_desktop COMMAND jietuba_result_windows_tests -o ${JIETUBA_TEST_REPORTS}/result_windows_desktop.txt,txt -platform windows theResultWindowFitsEveryLanguage)
        set_tests_properties(result_windows_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_ui_widgets_tests tests/test_ui_widgets.cpp)
    target_link_libraries(jietuba_ui_widgets_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_ui_widgets_tests PRIVATE JIETUBA_TRANSLATIONS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/resources/translations")
    add_test(NAME ui_widgets COMMAND jietuba_ui_widgets_tests -o ${JIETUBA_TEST_REPORTS}/ui_widgets.txt,txt)
    set_tests_properties(ui_widgets PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # The eyedropper's click catcher needs real windows and a real pointer.
        add_test(NAME ui_widgets_desktop COMMAND jietuba_ui_widgets_tests -o ${JIETUBA_TEST_REPORTS}/ui_widgets_desktop.txt,txt -platform windows eyedropperCatcherTakesTheClickOnTheDesktop
                 uiFontFallsBackToTheFontWindowsPicks aModelessWarningStaysAboveItsToolWindow fontMenusListEveryInstalledFamily)
        set_tests_properties(ui_widgets_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # Verify the kind buttons with the desktop's icons and fonts.
        add_test(NAME mosaic_panel_desktop COMMAND jietuba_ui_widgets_tests -o ${JIETUBA_TEST_REPORTS}/mosaic_panel_desktop.txt,txt -platform windows mosaicPanelKindsAreIconsNamedByTooltips)
        set_tests_properties(mosaic_panel_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # The translation bar's words in every language, measured with the desktop's fonts.
        add_test(NAME translation_panel_desktop COMMAND jietuba_ui_widgets_tests -o ${JIETUBA_TEST_REPORTS}/translation_panel_desktop.txt,txt -platform windows theTranslationBarFitsEveryLanguage)
        set_tests_properties(translation_panel_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # The save messages' corner toast in every language, measured with the desktop's fonts.
        add_test(NAME save_toast_desktop COMMAND jietuba_ui_widgets_tests -o ${JIETUBA_TEST_REPORTS}/save_toast_desktop.txt,txt -platform windows saveMessagesFitTheToastInEveryLanguage)
        set_tests_properties(save_toast_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
        # The confirmations that can be answered for good, likewise.
        add_test(NAME question_dialog_desktop COMMAND jietuba_ui_widgets_tests -o ${JIETUBA_TEST_REPORTS}/question_dialog_desktop.txt,txt -platform windows theQuestionDialogFitsEveryLanguage)
        set_tests_properties(question_dialog_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_save_image_dialog_tests tests/test_save_image_dialog.cpp)
    target_link_libraries(jietuba_save_image_dialog_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME save_image_dialog COMMAND jietuba_save_image_dialog_tests -o ${JIETUBA_TEST_REPORTS}/save_image_dialog.txt,txt)
    set_tests_properties(save_image_dialog PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Whether the size limit row fits needs real fonts.
        add_test(NAME save_image_dialog_desktop COMMAND jietuba_save_image_dialog_tests -o ${JIETUBA_TEST_REPORTS}/save_image_dialog_desktop.txt,txt -platform windows theSizeLimitRowFitsEveryLanguage)
        set_tests_properties(save_image_dialog_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_save_options_tests tests/test_save_options.cpp)
    target_link_libraries(jietuba_save_options_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME save_options COMMAND jietuba_save_options_tests -o ${JIETUBA_TEST_REPORTS}/save_options.txt,txt)
    set_tests_properties(save_options PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # The PP-OCR pack is not in the repository; the PP-OCR cases copy it from this folder when set.
    # CI names it in the environment.
    set(JIETUBA_PPOCR_MODELS "$ENV{JIETUBA_PPOCR_MODELS}" CACHE PATH "Folder holding the PP-OCR pack (models and onnxruntime.dll) for the OCR tests")
    qt_add_executable(jietuba_ocr_manager_tests tests/test_ocr_manager.cpp)
    target_link_libraries(jietuba_ocr_manager_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_ocr_manager_tests PRIVATE JIETUBA_OCR_FIXTURE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures")
    add_test(NAME ocr_manager COMMAND jietuba_ocr_manager_tests -o ${JIETUBA_TEST_REPORTS}/ocr_manager.txt,txt)
    set_tests_properties(ocr_manager PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;JIETUBA_PPOCR_MODELS=${JIETUBA_PPOCR_MODELS}")
    if(WIN32)
        # Stand-in oneocr.dll files: the variants lack one export each (see tests/fake_oneocr.cpp).
        foreach(variant IN ITEMS full legacy broken)
            add_library(fake_oneocr_${variant} SHARED tests/fake_oneocr.cpp)
            # The DLLs share one file name, so their import libraries and symbols get their own folders too.
            set(fake_dir "${CMAKE_CURRENT_BINARY_DIR}/fake_oneocr/${variant}")
            set_target_properties(fake_oneocr_${variant} PROPERTIES OUTPUT_NAME oneocr
                RUNTIME_OUTPUT_DIRECTORY "${fake_dir}" ARCHIVE_OUTPUT_DIRECTORY "${fake_dir}" PDB_OUTPUT_DIRECTORY "${fake_dir}")
            string(TOUPPER ${variant} variant_upper)
            target_compile_definitions(fake_oneocr_${variant} PRIVATE FAKE_ONEOCR_${variant_upper})
        endforeach()
        qt_add_executable(jietuba_snipping_tool_ocr_tests tests/test_snipping_tool_ocr.cpp)
        target_link_libraries(jietuba_snipping_tool_ocr_tests PRIVATE jietuba_lib Qt6::Test)
        add_dependencies(jietuba_snipping_tool_ocr_tests fake_oneocr_full fake_oneocr_legacy fake_oneocr_broken)
        target_compile_definitions(jietuba_snipping_tool_ocr_tests PRIVATE
            JIETUBA_FAKE_ONEOCR_FULL_DIR="$<TARGET_FILE_DIR:fake_oneocr_full>"
            JIETUBA_FAKE_ONEOCR_LEGACY_DIR="$<TARGET_FILE_DIR:fake_oneocr_legacy>"
            JIETUBA_FAKE_ONEOCR_BROKEN_DIR="$<TARGET_FILE_DIR:fake_oneocr_broken>")
        add_test(NAME snipping_tool_ocr COMMAND jietuba_snipping_tool_ocr_tests -o ${JIETUBA_TEST_REPORTS}/snipping_tool_ocr.txt,txt)
        set_tests_properties(snipping_tool_ocr PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
        add_dependencies(jietuba_ocr_manager_tests fake_oneocr_full)
        target_compile_definitions(jietuba_ocr_manager_tests PRIVATE JIETUBA_FAKE_ONEOCR_FULL_DIR="$<TARGET_FILE_DIR:fake_oneocr_full>")
    else()
        target_compile_definitions(jietuba_ocr_manager_tests PRIVATE JIETUBA_FAKE_ONEOCR_FULL_DIR="")
    endif()
    qt_add_executable(jietuba_ocr_bands_tests tests/test_ocr_bands.cpp)
    target_link_libraries(jietuba_ocr_bands_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME ocr_bands COMMAND jietuba_ocr_bands_tests -o ${JIETUBA_TEST_REPORTS}/ocr_bands.txt,txt)
    set_tests_properties(ocr_bands PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_formula_tests tests/test_formula_recognizer.cpp)
    target_link_libraries(jietuba_formula_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME formula_recognizer COMMAND jietuba_formula_tests -o ${JIETUBA_TEST_REPORTS}/formula_recognizer.txt,txt)
    qt_add_executable(jietuba_ppocr_models_tests tests/test_ppocr_models.cpp)
    target_link_libraries(jietuba_ppocr_models_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME ppocr_models COMMAND jietuba_ppocr_models_tests -o ${JIETUBA_TEST_REPORTS}/ppocr_models.txt,txt)
    set_tests_properties(ppocr_models PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;JIETUBA_PPOCR_MODELS=${JIETUBA_PPOCR_MODELS}")
    qt_add_executable(jietuba_bundled_runtime_tests tests/test_bundled_runtime.cpp)
    target_link_libraries(jietuba_bundled_runtime_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME bundled_runtime COMMAND jietuba_bundled_runtime_tests -o ${JIETUBA_TEST_REPORTS}/bundled_runtime.txt,txt)
    set_tests_properties(bundled_runtime PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # The HTTP client and the providers with a configurable address, against a local server.
    qt_add_executable(jietuba_http_provider_tests tests/test_http_providers.cpp)
    target_link_libraries(jietuba_http_provider_tests PRIVATE jietuba_lib Qt6::Test Qt6::Network)
    add_test(NAME http_providers COMMAND jietuba_http_provider_tests -o ${JIETUBA_TEST_REPORTS}/http_providers.txt,txt)
    set_tests_properties(http_providers PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # The packaged Explorer command's logic, the manifest it is registered by and its package script.
        qt_add_executable(jietuba_explorer_command_tests tests/test_explorer_command.cpp)
        target_link_libraries(jietuba_explorer_command_tests PRIVATE jietuba_lib jietuba_explorer_command_core Qt6::Test)
        target_compile_definitions(jietuba_explorer_command_tests PRIVATE JIETUBA_CPP_DIR="${CMAKE_CURRENT_SOURCE_DIR}"
            JIETUBA_EXPLORER_COMMAND_DLL="$<TARGET_FILE:jietuba_explorer_command>")
        add_dependencies(jietuba_explorer_command_tests jietuba_explorer_command)
        add_test(NAME explorer_command COMMAND jietuba_explorer_command_tests -o ${JIETUBA_TEST_REPORTS}/explorer_command.txt,txt)
        set_tests_properties(explorer_command PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
    # Cloud upload: the signature, addresses and keys, and the whole exchange against a local server.
    qt_add_executable(jietuba_upload_tests tests/test_upload.cpp)
    target_link_libraries(jietuba_upload_tests PRIVATE jietuba_lib Qt6::Test Qt6::Network)
    add_test(NAME upload COMMAND jietuba_upload_tests -o ${JIETUBA_TEST_REPORTS}/upload.txt,txt)
    set_tests_properties(upload PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_logger_tests tests/test_logger.cpp)
    target_link_libraries(jietuba_logger_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME logger COMMAND jietuba_logger_tests -o ${JIETUBA_TEST_REPORTS}/logger.txt,txt)
    set_tests_properties(logger PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # A scripted stand-in for the updater helper (not *_tests: it runs in the test's sandbox).
    add_executable(jietuba_fake_updater tests/fake_updater.cpp)
    target_link_libraries(jietuba_fake_updater PRIVATE Qt6::Core)
    qt_add_executable(jietuba_update_tests tests/test_update.cpp)
    target_link_libraries(jietuba_update_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_update_tests PRIVATE JIETUBA_FAKE_UPDATER_PATH="$<TARGET_FILE:jietuba_fake_updater>")
    add_dependencies(jietuba_update_tests jietuba_fake_updater)
    if(JIETUBA_UPDATES AND WIN32)
        qt_add_resources(jietuba_update_tests jietuba_updater_test PREFIX /updater BASE ${JIETUBA_UPDATER_DIR} FILES ${JIETUBA_UPDATER_EXE})
    endif()
    add_test(NAME updater COMMAND jietuba_update_tests -o ${JIETUBA_TEST_REPORTS}/updater.txt,txt)
    set_tests_properties(updater PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_pin_tests tests/test_pin.cpp)
    target_link_libraries(jietuba_pin_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME pin_window COMMAND jietuba_pin_tests -o ${JIETUBA_TEST_REPORTS}/pin_window.txt,txt)
    set_tests_properties(pin_window PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # A screen with two pixels per coordinate.
    add_test(NAME pin_dense_screen COMMAND jietuba_pin_tests -o ${JIETUBA_TEST_REPORTS}/pin_dense_screen.txt,txt
        aDensePinIsAsLargeAsItWasOnScreenAndKeepsItsPixels recognizedPixelsOfADensePinLieInItsScene exportsAreTheOriginalWhateverTheZoom)
    set_tests_properties(pin_dense_screen PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=2")
    if(WIN32)
        # Window styles and system frames only exist on real windows; the translation window needs a real screen's width beside the pin;
        # only Windows shows a pin without activating it.
        add_test(NAME pin_window_desktop COMMAND jietuba_pin_tests -o ${JIETUBA_TEST_REPORTS}/pin_window_desktop.txt,txt -platform windows clickThroughStyleSurvivesStayOnTopToggles aPinMadeDuringACaptureGoesRightBelowIt
            translatingAPinRecognizesThenTranslates aNewPinTakesKeyboardFocus
            hiddenPinsComeBackInTheirOrderAndANewPinShowsThem thePinToolbarShowsNoSystemOutlineOrShadow)
        set_tests_properties(pin_window_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_pin_session_tests tests/test_pin_session.cpp)
    target_link_libraries(jietuba_pin_session_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME pin_session COMMAND jietuba_pin_session_tests -o ${JIETUBA_TEST_REPORTS}/pin_session.txt,txt)
    set_tests_properties(pin_session PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Only Windows keeps the focus and a stacking order of windows.
        add_test(NAME pin_session_desktop COMMAND jietuba_pin_session_tests -o ${JIETUBA_TEST_REPORTS}/pin_session_desktop.txt,txt -platform windows restoredPinsLeaveTheFocusAndKeepTheirStackingOrder)
        set_tests_properties(pin_session_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_pin_media_tests tests/test_pin_media.cpp)
    target_link_libraries(jietuba_pin_media_tests PRIVATE jietuba_lib Qt6::Test)
    add_test(NAME pin_media COMMAND jietuba_pin_media_tests -o ${JIETUBA_TEST_REPORTS}/pin_media.txt,txt)
    set_tests_properties(pin_media PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # The question about a drop in every language, measured with the desktop's fonts.
        add_test(NAME drop_question_desktop COMMAND jietuba_pin_media_tests -o ${JIETUBA_TEST_REPORTS}/drop_question_desktop.txt,txt -platform windows theDropQuestionFitsEveryLanguage)
        set_tests_properties(drop_question_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    # The offscreen run has two screens and changes them at run time through the offscreen platform's
    # native interface, a private header.
    find_package(Qt6 QUIET COMPONENTS GuiPrivate)
    qt_add_executable(jietuba_screen_annotation_tests tests/test_screen_annotation.cpp)
    target_link_libraries(jietuba_screen_annotation_tests PRIVATE jietuba_lib Qt6::Test Qt6::GuiPrivate)
    if(WIN32)
        target_link_libraries(jietuba_screen_annotation_tests PRIVATE mfplat mfreadwrite mfuuid)
    endif()
    # The recording test runs the real MP4 worker, which is the application itself.
    target_compile_definitions(jietuba_screen_annotation_tests PRIVATE JIETUBA_APP_PATH="$<TARGET_FILE:jietuba_cpp>")
    add_dependencies(jietuba_screen_annotation_tests jietuba_cpp)
    add_test(NAME screen_annotation COMMAND jietuba_screen_annotation_tests -o ${JIETUBA_TEST_REPORTS}/screen_annotation.txt,txt)
    set_tests_properties(screen_annotation PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        # Window styles, focus, hit testing and screen capture of the real layers.
        add_test(NAME screen_annotation_desktop COMMAND jietuba_screen_annotation_tests -o ${JIETUBA_TEST_REPORTS}/screen_annotation_desktop.txt,txt -platform windows)
        set_tests_properties(screen_annotation_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")
    endif()
    qt_add_executable(jietuba_parity_tests tests/test_parity.cpp)
    target_link_libraries(jietuba_parity_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_parity_tests PRIVATE JIETUBA_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/parity.json")
    add_test(NAME python_behavior_parity COMMAND jietuba_parity_tests -o ${JIETUBA_TEST_REPORTS}/python_behavior_parity.txt,txt)
    set_tests_properties(python_behavior_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    qt_add_executable(jietuba_canvas_parity_tests tests/test_canvas_parity.cpp)
    target_link_libraries(jietuba_canvas_parity_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_canvas_parity_tests PRIVATE JIETUBA_CANVAS_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/canvas.json")
    add_test(NAME python_canvas_parity COMMAND jietuba_canvas_parity_tests -o ${JIETUBA_TEST_REPORTS}/python_canvas_parity.txt,txt)
    set_tests_properties(python_canvas_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    if(WIN32)
        add_test(NAME python_canvas_windows_parity COMMAND jietuba_canvas_parity_tests -o ${JIETUBA_TEST_REPORTS}/python_canvas_windows_parity.txt,txt -platform windows)
        set_tests_properties(python_canvas_windows_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows;JIETUBA_CANVAS_FIXTURE=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/canvas-windows.json")
    endif()
    qt_add_executable(jietuba_freehand_tests tests/test_freehand.cpp)
    target_link_libraries(jietuba_freehand_tests PRIVATE jietuba_lib Qt6::Test)
    target_compile_definitions(jietuba_freehand_tests PRIVATE JIETUBA_FREEHAND_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/freehand.json")
    add_test(NAME python_freehand_parity COMMAND jietuba_freehand_tests -o ${JIETUBA_TEST_REPORTS}/python_freehand_parity.txt,txt)
    set_tests_properties(python_freehand_parity PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    # Settings and data are the user's real ones: every test executable starts in
    # the throwaway sandbox of tests/test_sandbox.cpp, however it is launched.
    add_library(jietuba_test_sandbox OBJECT tests/test_sandbox.cpp)
    target_link_libraries(jietuba_test_sandbox PRIVATE jietuba_lib)
    if(APPLE)
        # Reads the system pasteboard for the tests (tests/mac_test_pasteboard.h).
        target_sources(jietuba_test_sandbox PRIVATE tests/mac_test_pasteboard.mm)
        set_source_files_properties(tests/mac_test_pasteboard.mm PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    endif()
    if(JIETUBA_LEAK_CHECK)
        target_sources(jietuba_test_sandbox PRIVATE tests/leak_check.cpp)
        target_compile_definitions(jietuba_test_sandbox PRIVATE JIETUBA_SOURCE_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
    endif()
    # With a shared Qt, its DLLs are copied beside the executables and qt.conf points at its plugins, so
    # tests run without Qt's bin on PATH. ctest starts them in the default error mode, where a missing
    # DLL blocks the test on a system dialog until its timeout.
    get_target_property(jietuba_qt_core_type Qt6::Core TYPE)
    if(WIN32 AND jietuba_qt_core_type STREQUAL "SHARED_LIBRARY")
        set(jietuba_test_runtime ON)
        set(jietuba_runtime_dlls "$<TARGET_RUNTIME_DLLS:jietuba_cpp>")
    endif()
    if(WIN32)
        # ctest runs every test through this launcher, which turns off Windows' missing-DLL dialogs
        # for the test and everything it starts (tests/test_launcher.cpp).
        add_executable(jietuba_test_launcher tests/test_launcher.cpp)
    endif()
    get_property(jietuba_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(target IN LISTS jietuba_targets)
        if(target MATCHES "_tests$" OR target STREQUAL "jietuba_paragraph_tool" OR target STREQUAL "jietuba_table_tool" OR target STREQUAL "jietuba_ui_gallery")
            target_link_libraries(${target} PRIVATE jietuba_test_sandbox)
            add_dependencies(${target} jietuba_native)
            if(MSVC)
                # Without optimisation (the coverage build) the larger test files pass the default section limit.
                target_compile_options(${target} PRIVATE /bigobj)
            endif()
            if(WIN32)
                set_target_properties(${target} PROPERTIES TEST_LAUNCHER "$<TARGET_FILE:jietuba_test_launcher>")
                add_dependencies(${target} jietuba_test_launcher)
            endif()
            if(JIETUBA_LEAK_CHECK)
                target_compile_options(${target} PRIVATE "/FI${CMAKE_CURRENT_SOURCE_DIR}/tests/leak_check.h")
            endif()
            if(jietuba_test_runtime)
                list(APPEND jietuba_runtime_dlls "$<TARGET_RUNTIME_DLLS:${target}>")
                add_dependencies(${target} jietuba_test_runtime)
            endif()
        endif()
    endforeach()
    if(jietuba_test_runtime)
        # The updater tests copy the stand-in helper away from the DLLs beside it.
        set_tests_properties(updater PROPERTIES ENVIRONMENT_MODIFICATION "PATH=path_list_prepend:$<TARGET_FILE_DIR:Qt6::Core>")
        add_custom_target(jietuba_test_runtime
            COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<REMOVE_DUPLICATES:${jietuba_runtime_dlls}>" "$<TARGET_FILE_DIR:jietuba_cpp>"
            COMMAND_EXPAND_LISTS VERBATIM)
        add_dependencies(jietuba_cpp jietuba_test_runtime)
        file(GENERATE OUTPUT "$<TARGET_FILE_DIR:jietuba_cpp>/qt.conf" CONTENT "[Paths]\nPrefix=${QT6_INSTALL_PREFIX}\n")
    endif()
    # ctest -j: the clipboard tests share the system clipboard, so they take turns. So do these others
    # that write it; a write waits only briefly for another holder, and a paste is then dropped.
    set(jietuba_clipboard_writers python_core_parity translation_ui pin_window screenshot_window)
    get_property(jietuba_tests DIRECTORY PROPERTY TESTS)
    foreach(test IN LISTS jietuba_tests)
        if(test MATCHES "clipboard" OR test IN_LIST jietuba_clipboard_writers)
            set_property(TEST ${test} APPEND PROPERTY RESOURCE_LOCK system_clipboard)
        endif()
    endforeach()
    # Loading the Snipping Tool engine clears the shared test cache of other versions' copies, and
    # two processes loading it at once can fail or hang, so these take turns.
    set(jietuba_oneocr_users ocr_manager ocr_bands result_windows pin_window)
    if(WIN32)
        list(APPEND jietuba_oneocr_users snipping_tool_ocr result_windows_desktop)
    endif()
    foreach(test IN LISTS jietuba_oneocr_users)
        set_property(TEST ${test} APPEND PROPERTY RESOURCE_LOCK oneocr_test_cache)
    endforeach()
    if(APPLE)
        # A test stuck in a system panel or an event loop ends by itself.
        set_tests_properties(${jietuba_tests} PROPERTIES TIMEOUT 300)
    endif()
endif()
install(TARGETS jietuba_cpp RUNTIME DESTINATION . BUNDLE DESTINATION .)
