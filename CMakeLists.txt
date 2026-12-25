cmake_minimum_required(VERSION 3.16)
project(hackrf_waterfall VERSION 1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)  # compiles resources/appicon.qrc (window/taskbar icon)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release)
endif()

option(BUILD_TESTS "Build the DSP unit test" ON)
option(HACKRF_FETCH "Build libhackrf from source if no installed copy is found" ON)
set(HACKRF_GIT_TAG "v2026.01.3" CACHE STRING "libhackrf release to build when HACKRF_FETCH is used")

# ---- Qt (6 preferred, 5.12+ works) -------------------------------------------
find_package(QT NAMES Qt6 Qt5 REQUIRED COMPONENTS Widgets)
find_package(Qt${QT_VERSION_MAJOR} REQUIRED COMPONENTS Widgets)

# ---- libhackrf: pkg-config first, then a manual search (Windows/vcpkg) ---------
find_package(PkgConfig QUIET)
if(PKG_CONFIG_FOUND)
  pkg_check_modules(HACKRF QUIET IMPORTED_TARGET libhackrf)
endif()
if(TARGET PkgConfig::HACKRF)
  set(HACKRF_TARGET PkgConfig::HACKRF)
  set(HACKRF_CHECK_INCLUDES ${HACKRF_INCLUDE_DIRS})
  set(HACKRF_CHECK_LIBS ${HACKRF_LINK_LIBRARIES})
else()
  find_path(HACKRF_INCLUDE_DIR hackrf.h PATH_SUFFIXES libhackrf)
  find_library(HACKRF_LIBRARY NAMES hackrf libhackrf)
  if(HACKRF_INCLUDE_DIR AND HACKRF_LIBRARY)
    add_library(hackrf_imported UNKNOWN IMPORTED)
    set_target_properties(hackrf_imported PROPERTIES
      IMPORTED_LOCATION "${HACKRF_LIBRARY}"
      INTERFACE_INCLUDE_DIRECTORIES "${HACKRF_INCLUDE_DIR}")
    set(HACKRF_TARGET hackrf_imported)
    set(HACKRF_CHECK_INCLUDES ${HACKRF_INCLUDE_DIR})
    set(HACKRF_CHECK_LIBS ${HACKRF_LIBRARY})
  elseif(HACKRF_FETCH)
    # No installed libhackrf (the usual case on Windows, where vcpkg has no port for it):
    # download the source and compile hackrf.c into a static library. Needs libusb-1.0 and
    # pthreads, which vcpkg.json provides on Windows.
    if(CMAKE_VERSION VERSION_LESS 3.18)
      message(FATAL_ERROR "Building libhackrf from source needs CMake 3.18+.")
    endif()
    enable_language(C)
    include(FetchContent)
    FetchContent_Declare(hackrf_src
      GIT_REPOSITORY https://github.com/greatscottgadgets/hackrf.git
      GIT_TAG ${HACKRF_GIT_TAG}
      GIT_SHALLOW TRUE
      GIT_SUBMODULES ""
      SOURCE_SUBDIR do-not-add-subdirectory)
    FetchContent_MakeAvailable(hackrf_src)
    set(_hackrf_dir "${hackrf_src_SOURCE_DIR}/host/libhackrf/src")

    find_path(LIBUSB_INCLUDE_DIR libusb.h PATH_SUFFIXES libusb-1.0)
    find_library(LIBUSB_LIBRARY NAMES usb-1.0 libusb-1.0)
    if(NOT LIBUSB_INCLUDE_DIR OR NOT LIBUSB_LIBRARY)
      message(FATAL_ERROR "libusb-1.0 not found (needed to build libhackrf).")
    endif()

    add_library(hackrf_static STATIC "${_hackrf_dir}/hackrf.c")
    target_include_directories(hackrf_static PUBLIC "${_hackrf_dir}" PRIVATE "${LIBUSB_INCLUDE_DIR}")
    target_compile_definitions(hackrf_static PRIVATE
      LIBRARY_VERSION="${HACKRF_GIT_TAG}" LIBRARY_RELEASE="${HACKRF_GIT_TAG}")
    target_link_libraries(hackrf_static PRIVATE "${LIBUSB_LIBRARY}")
    if(MSVC)
      target_compile_definitions(hackrf_static PRIVATE _CRT_SECURE_NO_WARNINGS)
      find_package(PThreads4W REQUIRED)
      target_link_libraries(hackrf_static PRIVATE PThreads4W::PThreads4W)
    else()
      find_package(Threads REQUIRED)
      target_link_libraries(hackrf_static PRIVATE Threads::Threads)
    endif()
    set(HACKRF_TARGET hackrf_static)
    set(HAVE_HACKRF_START_RX_SWEEP 1)  # every release new enough to fetch has it
  else()
    message(FATAL_ERROR "libhackrf not found. Install libhackrf-dev, set HACKRF_INCLUDE_DIR / HACKRF_LIBRARY, "
                        "or turn on HACKRF_FETCH to build it from source.")
  endif()
endif()

# Newer libhackrf has a dedicated start call for sweep mode; older ones use hackrf_start_rx.
if(NOT DEFINED HAVE_HACKRF_START_RX_SWEEP)
  include(CheckCXXSymbolExists)
  set(CMAKE_REQUIRED_INCLUDES ${HACKRF_CHECK_INCLUDES})
  set(CMAKE_REQUIRED_LIBRARIES ${HACKRF_CHECK_LIBS})
  check_cxx_symbol_exists(hackrf_start_rx_sweep "hackrf.h" HAVE_HACKRF_START_RX_SWEEP)
  unset(CMAKE_REQUIRED_INCLUDES)
  unset(CMAKE_REQUIRED_LIBRARIES)
endif()

# ---- miniaudio (single header, audio output for listening) ----------------------
find_path(MINIAUDIO_INCLUDE_DIR miniaudio.h)
if(NOT MINIAUDIO_INCLUDE_DIR)
  set(MINIAUDIO_VERSION "0.11.26")
  set(_ma "${CMAKE_BINARY_DIR}/miniaudio/miniaudio.h")
  if(NOT EXISTS "${_ma}")
    message(STATUS "Downloading miniaudio ${MINIAUDIO_VERSION}")
    file(DOWNLOAD "https://raw.githubusercontent.com/mackron/miniaudio/${MINIAUDIO_VERSION}/miniaudio.h" "${_ma}"
         STATUS _ma_status TLS_VERIFY ON)
    list(GET _ma_status 0 _ma_rc)
    if(NOT _ma_rc EQUAL 0)
      file(REMOVE "${_ma}")
      message(FATAL_ERROR "miniaudio.h not found and download failed. Install miniaudio or set MINIAUDIO_INCLUDE_DIR.")
    endif()
  endif()
  set(MINIAUDIO_INCLUDE_DIR "${CMAKE_BINARY_DIR}/miniaudio" CACHE PATH "" FORCE)
endif()

# The listening path processes 4.8 million samples/s, which an unoptimised debug build can't keep
# up with. Those files are always compiled with optimisation; MSVC's /RTC run-time checks can't be
# combined with that, so they're dropped from this project's debug flags.
if(MSVC)
  string(REGEX REPLACE "/RTC[1csu]+" "" CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG}")
  set(FAST_DSP_FLAGS /O2 /Ob2)
else()
  set(FAST_DSP_FLAGS -O2)
endif()

# ---- App ----------------------------------------------------------------------
# App icon: the .ico is linked into the .exe via the Windows resource script (Explorer / taskbar),
# and the .qrc embeds a PNG that main.cpp sets as the window icon.
set(APP_RESOURCES resources/appicon.qrc)
if(WIN32)
  list(APPEND APP_RESOURCES resources/app.rc)
endif()

add_executable(hackrf_waterfall WIN32
  ${APP_RESOURCES}
  src/main.cpp
  src/mainwindow.cpp        src/mainwindow.h
  src/hackrfsource.cpp      src/hackrfsource.h
  src/hackrfstream.cpp      src/hackrfstream.h
  src/hackrflistener.cpp    src/hackrflistener.h
  src/blescanner.cpp        src/blescanner.h
  src/bleview.cpp           src/bleview.h
  src/dmrscanner.cpp        src/dmrscanner.h
  src/dmrview.cpp           src/dmrview.h
  src/signallistview.cpp    src/signallistview.h
  src/audiooutput.cpp       src/audiooutput.h
  src/simulatedsource.cpp   src/simulatedsource.h
  src/spectrumwidget.cpp    src/spectrumwidget.h
  src/waterfallwidget.cpp   src/waterfallwidget.h
  src/sweepsource.h src/dsp.h src/demod.h src/ble.h src/dmr.h src/channels.h src/signalfinder.h src/plotutil.h
)
set_source_files_properties(src/hackrfstream.cpp src/hackrflistener.cpp src/blescanner.cpp
                            src/dmrscanner.cpp
                            PROPERTIES COMPILE_OPTIONS "${FAST_DSP_FLAGS}")
target_include_directories(hackrf_waterfall PRIVATE "${MINIAUDIO_INCLUDE_DIR}")
target_link_libraries(hackrf_waterfall PRIVATE Qt${QT_VERSION_MAJOR}::Widgets ${HACKRF_TARGET})
if(NOT WIN32)
  find_package(Threads REQUIRED)
  target_link_libraries(hackrf_waterfall PRIVATE Threads::Threads ${CMAKE_DL_LIBS})
endif()
if(APPLE)
  target_link_libraries(hackrf_waterfall PRIVATE "-framework CoreFoundation" "-framework CoreAudio" "-framework AudioToolbox")
endif()
if(HAVE_HACKRF_START_RX_SWEEP)
  target_compile_definitions(hackrf_waterfall PRIVATE HAVE_HACKRF_START_RX_SWEEP)
endif()
if(MSVC)
  target_compile_definitions(hackrf_waterfall PRIVATE _USE_MATH_DEFINES NOMINMAX)
endif()
# Qt can't start on Windows without its platform plugin next to the exe (platforms/qwindows.dll).
# vcpkg copies the regular DLLs automatically but not this one.
if(WIN32 AND TARGET Qt${QT_VERSION_MAJOR}::QWindowsIntegrationPlugin)
  add_custom_command(TARGET hackrf_waterfall POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:hackrf_waterfall>/platforms"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:Qt${QT_VERSION_MAJOR}::QWindowsIntegrationPlugin>"
            "$<TARGET_FILE_DIR:hackrf_waterfall>/platforms/")
endif()
install(TARGETS hackrf_waterfall RUNTIME DESTINATION bin)

# ---- Tests (pure C++, no Qt / hardware needed) --------------------------------
if(BUILD_TESTS)
  enable_testing()
  add_executable(dsp_test tests/dsp_test.cpp)
  add_test(NAME dsp_test COMMAND dsp_test)
  add_executable(demod_test tests/demod_test.cpp)
  target_compile_options(demod_test PRIVATE ${FAST_DSP_FLAGS})
  add_test(NAME demod_test COMMAND demod_test)
  add_executable(ble_test tests/ble_test.cpp)
  target_compile_options(ble_test PRIVATE ${FAST_DSP_FLAGS})
  add_test(NAME ble_test COMMAND ble_test)
  add_executable(channels_test tests/channels_test.cpp)
  add_test(NAME channels_test COMMAND channels_test)
  add_executable(dmr_test tests/dmr_test.cpp)
  target_compile_options(dmr_test PRIVATE ${FAST_DSP_FLAGS})
  add_test(NAME dmr_test COMMAND dmr_test)
  add_executable(signalfinder_test tests/signalfinder_test.cpp)
  add_test(NAME signalfinder_test COMMAND signalfinder_test)
endif()
