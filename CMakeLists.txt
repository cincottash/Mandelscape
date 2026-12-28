cmake_minimum_required(VERSION 3.21)

# The app's name lives here (and nowhere else): rename it in one place.
set(APP_NAME "Mandelscape")
set(APP_TITLE "Mandelscape")
# The name the app had before (v0.0.6 and older): its settings folder and saved choices are taken over once.
set(APP_OLD_NAME "mandelbrotSet")
set(APP_ORG "cincottash")
project(${APP_NAME} VERSION 0.1.0 LANGUAGES CXX)
# Release builds pass the real version (e.g. -DRELEASE_VERSION=1.2.3); local builds show 0.1.0-dev.
set(RELEASE_VERSION "" CACHE STRING "Version shown in the app (set by the release workflow)")
if(RELEASE_VERSION)
    set(APP_VERSION "${RELEASE_VERSION}")
else()
    set(APP_VERSION "${PROJECT_VERSION}-dev")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif()

# STATIC_BUILD=ON (with a static Qt) makes one self-contained exe: Qt and every library it uses are linked in,
# so nothing has to be installed next to it. Development builds leave it OFF for faster linking.
option(STATIC_BUILD "Link everything statically (release exe)" OFF)
if(STATIC_BUILD AND MINGW)
    set(CMAKE_FIND_LIBRARY_SUFFIXES .a)          # prefer libfoo.a over the DLL import library libfoo.dll.a
    set(PKG_CONFIG_USE_STATIC_LIBS ON)
    set(CMAKE_EXE_LINKER_FLAGS "${CMAKE_EXE_LINKER_FLAGS} -static")
    # Libraries the static Qt dependencies (OpenSSL's libcrypto, FreeType) need but don't declare. They must come
    # last on the link line, after the libraries that use them.
    set(CMAKE_CXX_STANDARD_LIBRARIES "${CMAKE_CXX_STANDARD_LIBRARIES} -lbz2 -lbrotlidec -lbrotlicommon -lws2_32 -lcrypt32 -liphlpapi -lbcrypt")
endif()

# Linux: link OpenGL as libGL, which Qt needs anyway. CMake's default (libOpenGL and libGLX, never called directly) kept
# the app from starting where libOpenGL isn't installed, such as a standard Ubuntu 26.04.
set(OpenGL_GL_PREFERENCE LEGACY)
find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets Svg OpenGL OpenGLWidgets Concurrent)
if(STATIC_BUILD AND MINGW AND TARGET harfbuzz::harfbuzz)
    # harfbuzz's CMake package always points at its DLL; use the static library instead.
    find_library(HARFBUZZ_STATIC NAMES libharfbuzz.a REQUIRED)
    set_target_properties(harfbuzz::harfbuzz PROPERTIES IMPORTED_LOCATION "${HARFBUZZ_STATIC}" IMPORTED_IMPLIB "${HARFBUZZ_STATIC}")
    # ...and everything the static harfbuzz needs (graphite2, glib, ...), as its pkg-config file lists them.
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(HB_STATIC REQUIRED harfbuzz)
    foreach(lib IN LISTS HB_STATIC_STATIC_LIBRARIES)
        string(APPEND CMAKE_CXX_STANDARD_LIBRARIES " -l${lib}")
    endforeach()
endif()
qt_standard_project_setup()

# Arbitrary-precision math for the view's center and the reference orbit.
find_path(MPFR_INCLUDE_DIR mpfr.h REQUIRED)
find_library(MPFR_LIBRARY NAMES mpfr REQUIRED)
find_library(GMP_LIBRARY NAMES gmp REQUIRED)
# Animated WebP for zoom movies.
find_library(WEBPMUX_LIBRARY NAMES webpmux REQUIRED)
find_library(WEBP_LIBRARY NAMES webp REQUIRED)
find_library(SHARPYUV_LIBRARY NAMES sharpyuv)
set(WEBP_LIBRARIES ${WEBPMUX_LIBRARY} ${WEBP_LIBRARY})
if(SHARPYUV_LIBRARY)
    list(APPEND WEBP_LIBRARIES ${SHARPYUV_LIBRARY})
endif()

file(GLOB CORE_SOURCES CONFIGURE_DEPENDS src/core/*.cpp src/render/*.cpp)
file(GLOB APP_SOURCES CONFIGURE_DEPENDS src/app/*.cpp)

# The engine (no windows) is a library of its own, so the local tests can link the same code.
add_library(engine STATIC ${CORE_SOURCES})
target_include_directories(engine PUBLIC src ${MPFR_INCLUDE_DIR})
target_link_libraries(engine PUBLIC Qt6::Gui Qt6::OpenGL ${MPFR_LIBRARY} ${GMP_LIBRARY})
target_compile_definitions(engine PUBLIC
    APP_NAME="${APP_NAME}" APP_TITLE="${APP_TITLE}" APP_ORG="${APP_ORG}" APP_VERSION="${APP_VERSION}"
    APP_OLD_NAME="${APP_OLD_NAME}")
if(STATIC_BUILD AND MINGW)
    # MSYS2's gmp.h and mpfr.h declare every function as imported from a DLL unless told that the static
    # libraries are linked. Without this the link fails with "undefined reference to __imp_mpfr_...".
    target_compile_definitions(engine PUBLIC GMP_STATICLIB MPFR_STATICLIB)
endif()
qt_add_resources(engine shaders PREFIX "/shaders" BASE src/render/shaders FILES
    src/render/shaders/iterate.comp src/render/shaders/colorize.frag src/render/shaders/display.frag
    src/render/shaders/fullscreen.vert src/render/shaders/boxes.comp src/render/shaders/bloom.frag
    src/render/shaders/sphere.frag src/render/shaders/resample.comp src/render/shaders/buddha.comp
    src/render/shaders/buddha.frag)

set(SOURCES ${APP_SOURCES})
if(WIN32)
    list(APPEND SOURCES packaging/app.rc)
    # The build doesn't see that app.rc uses icon.ico: without this, a new icon keeps the old one in the exe.
    if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/packaging/icon.ico)
        set_source_files_properties(packaging/app.rc PROPERTIES OBJECT_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/packaging/icon.ico)
    endif()
endif()

qt_add_executable(app WIN32 ${SOURCES})
set_target_properties(app PROPERTIES OUTPUT_NAME ${APP_NAME})
target_include_directories(app PRIVATE src)
target_link_libraries(app PRIVATE engine Qt6::Widgets Qt6::Svg Qt6::OpenGLWidgets Qt6::Concurrent ${WEBP_LIBRARIES})

if(STATIC_BUILD AND MINGW)
    # MSYS2's static libmpfr.a (mpfr 4.2.2-4) was itself compiled with GMP's functions declared as imported from a
    # DLL: it asks for pointers named __imp___gmpn_... that only the DLL's import library has, and the link fails
    # with "undefined reference to __imp___gmpn_rshift". Every such pointer the library asks for is defined here,
    # pointing at the function in the static libgmp.a. Nothing is generated when the library asks for none.
    execute_process(COMMAND ${CMAKE_NM} -u ${MPFR_LIBRARY} OUTPUT_VARIABLE MPFR_UNDEFINED ERROR_QUIET)
    string(REGEX MATCHALL "__imp___gmp[A-Za-z0-9_]+" GMP_IMPORTS "${MPFR_UNDEFINED}")
    list(REMOVE_DUPLICATES GMP_IMPORTS)
    list(LENGTH GMP_IMPORTS GMP_IMPORT_COUNT)
    message(STATUS "libmpfr.a asks for ${GMP_IMPORT_COUNT} GMP import pointers")
    set(GMP_IMPORT_SOURCE "// Generated by CMakeLists.txt (see there): what libmpfr.a expects of a GMP DLL.\nextern \"C\" {\n")
    foreach(pointer IN LISTS GMP_IMPORTS)
        string(REGEX REPLACE "^__imp_" "" symbol "${pointer}")
        string(APPEND GMP_IMPORT_SOURCE "extern char ${symbol};\nvoid* ${pointer} = &${symbol};\n")
    endforeach()
    string(APPEND GMP_IMPORT_SOURCE "}\n")
    file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/gmp_imports.cpp CONTENT "${GMP_IMPORT_SOURCE}")
    # In the exe itself, not in a library: the linker reads libmpfr.a after ours and wouldn't come back for them.
    target_sources(app PRIVATE ${CMAKE_BINARY_DIR}/gmp_imports.cpp)
    set_source_files_properties(${CMAKE_BINARY_DIR}/gmp_imports.cpp PROPERTIES GENERATED TRUE SKIP_AUTOGEN ON)
endif()

if(STATIC_BUILD)
    # Only the image plugins the app uses (SVG for icons and style-sheet images, JPEG for Save Picture; PNG is part of
    # Qt itself).
    qt_import_plugins(app
        INCLUDE_BY_TYPE imageformats Qt6::QSvgPlugin Qt6::QJpegPlugin
        INCLUDE_BY_TYPE iconengines Qt6::QSvgIconPlugin)
    if(WIN32)
        # The normal Windows display plugin, plus "offscreen" for invisible tests (QT_QPA_PLATFORM=offscreen).
        qt_import_plugins(app INCLUDE_BY_TYPE platforms Qt6::QWindowsIntegrationPlugin Qt6::QOffscreenIntegrationPlugin)
    endif()
endif()

qt_add_resources(app resources PREFIX "/" BASE resources FILES
    resources/check.svg resources/check_dark.svg resources/icon.svg
    resources/down_light.svg resources/down_dark.svg resources/up_light.svg resources/up_dark.svg)

# Translations (File > Settings > Language): the app's own, and Qt's for its own windows and buttons (file dialogs,
# Yes/No) where this Qt has them. Without Qt's file, those few show in English; the app's own text is unaffected.
set(I18N_FILES src/app/i18n/es.json)
foreach(lang IN ITEMS es)
    find_file(QT_I18N_${lang} qtbase_${lang}.qm
        PATHS "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_TRANSLATIONS}" "${QT6_INSTALL_PREFIX}/translations"
              "${QT6_INSTALL_PREFIX}/share/qt6/translations"
        NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    if(QT_I18N_${lang})
        configure_file("${QT_I18N_${lang}}" "${CMAKE_CURRENT_BINARY_DIR}/i18n/qtbase_${lang}.qm" COPYONLY)
        list(APPEND I18N_BUILT "${CMAKE_CURRENT_BINARY_DIR}/i18n/qtbase_${lang}.qm")
    else()
        message(STATUS "Qt's own ${lang} translation (qtbase_${lang}.qm) not found: its dialogs stay in English")
    endif()
endforeach()
qt_add_resources(app i18n PREFIX "/i18n" BASE src/app/i18n FILES ${I18N_FILES})
if(I18N_BUILT)
    qt_add_resources(app i18n_qt PREFIX "/i18n" BASE "${CMAKE_CURRENT_BINARY_DIR}/i18n" FILES ${I18N_BUILT})
endif()

if(WIN32)
    # Media Foundation: Windows' own H.264 encoder for MP4 zoom movies.
    target_link_libraries(app PRIVATE user32 dwmapi mfplat mfreadwrite mfuuid ole32)
    target_compile_definitions(app PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
    if(MINGW)
        # No compiler runtime DLLs next to the exe; strip debug symbols from release builds.
        target_link_options(app PRIVATE -static-libgcc -static-libstdc++ $<$<CONFIG:Release>:-s>)
    endif()
endif()

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(engine PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_compile_options(app PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

install(TARGETS app RUNTIME DESTINATION bin)
