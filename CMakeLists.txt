cmake_minimum_required(VERSION 3.24)
project(libtiff_cpp LANGUAGES C CXX)

include(FetchContent)
include(GNUInstallDirs)
FetchContent_Declare(libtiff
    GIT_REPOSITORY https://gitlab.com/libtiff/libtiff.git
    GIT_TAG        v4.7.2 # .github/upstream-check.sh reads and bumps this line
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none # only downloads; added below, where EXCLUDE_FROM_ALL can be given
)
FetchContent_Declare(zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG        v1.3.2 # the tag of zlib-cpp
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none
)
FetchContent_MakeAvailable(libtiff zlib)

# Static libraries only: no tools, no tests. EXCLUDE_FROM_ALL also drops the install rules of both: ours below put
# everything where it cannot overwrite a system libtiff or zlib.
set(ZLIB_BUILD_SHARED OFF)
set(ZLIB_BUILD_TESTING OFF)
set(ZLIB_INSTALL OFF)
if(NOT TARGET zlibstatic) # zlib-cpp in the same project adds the same one
    add_subdirectory(${zlib_SOURCE_DIR} ${zlib_BINARY_DIR} EXCLUDE_FROM_ALL)
endif()
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW) # option() keeps the variables set here
set(tiff-static ON)
foreach(part tiff-tools tiff-tests tiff-contrib tiff-docs tiff-install tiff-cxx
        thunder next logluv pixarlog libdeflate jpeg old-jpeg jpeg12 jbig lerc lzma zstd webp)
    set(${part} OFF)
endforeach()
# Off even when the machine has them: libtiff must not so much as look for them.
foreach(package Deflate JPEG libjpeg-turbo JBIG LERC liblzma ZSTD WebP OpenGL GLUT)
    set(CMAKE_DISABLE_FIND_PACKAGE_${package} ON)
endforeach()
# Answers libtiff's find_package(ZLIB), so it needs no system zlib. It only compiles against zlib here, never links.
set(zlib ON)
set(ZLIB_INCLUDE_DIR ${zlib_SOURCE_DIR})
set(ZLIB_LIBRARY zlibstatic)
add_subdirectory(${libtiff_SOURCE_DIR} ${libtiff_BINARY_DIR} EXCLUDE_FROM_ALL)
# First, so these win when the user's project has already found a system zlib.
target_include_directories(tiff BEFORE PRIVATE ${zlib_BINARY_DIR} ${zlib_SOURCE_DIR})
# libtiff's version resource would end up in the user's program.
get_target_property(tiff_sources tiff SOURCES)
list(FILTER tiff_sources EXCLUDE REGEX "[.]rc$")
set_target_properties(tiff PROPERTIES SOURCES "${tiff_sources}")

# The objects of both as one library of our own: zlib-cpp already exports its target, and CMake refuses to generate
# when a target is in two export sets.
add_library(libtiff_cpp_c STATIC $<TARGET_OBJECTS:tiff> $<TARGET_OBJECTS:zlibstatic>)
set_target_properties(libtiff_cpp_c PROPERTIES LINKER_LANGUAGE C)
if(UNIX)
    target_link_libraries(libtiff_cpp_c PUBLIC m)
endif()
target_include_directories(libtiff_cpp_c PUBLIC
    $<BUILD_INTERFACE:${libtiff_SOURCE_DIR}/libtiff>
    $<BUILD_INTERFACE:${libtiff_BINARY_DIR}/libtiff> # tiffconf.h, tiffvers.h
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/libtiff_cpp>)

# C++17 stand-ins for std::expected and std::span (header-only; the header picks std:: when it can).
# SOURCE_SUBDIR points nowhere on purpose: we only need their headers, not their CMake projects.
FetchContent_Declare(tl_expected
    GIT_REPOSITORY https://github.com/TartanLlama/expected.git
    GIT_TAG        v1.3.1
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_Declare(span_lite
    GIT_REPOSITORY https://github.com/martinmoene/span-lite.git
    GIT_TAG        v0.11.0
    GIT_SHALLOW    TRUE
    SOURCE_SUBDIR  none)
FetchContent_MakeAvailable(tl_expected span_lite)

add_library(libtiff_cpp INTERFACE)
add_library(libtiff_cpp::libtiff_cpp ALIAS libtiff_cpp) # same name as after find_package
target_include_directories(libtiff_cpp INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${tl_expected_SOURCE_DIR}/include>
    $<BUILD_INTERFACE:${span_lite_SOURCE_DIR}/include>
    # libtiff_cpp/ first: our tiff.h and stand-ins win over other copies in the same prefix
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/libtiff_cpp>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(libtiff_cpp INTERFACE libtiff_cpp_c)
target_compile_features(libtiff_cpp INTERFACE cxx_std_17)

# cmake --install, then find_package(libtiff_cpp CONFIG) + libtiff_cpp::libtiff_cpp.
install(FILES include/tiff.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
# libtiff's headers and the stand-ins in a subdirectory, so they never overwrite another package's copy of the same
# files (a system libtiff installs tiff.h too).
install(FILES ${libtiff_SOURCE_DIR}/libtiff/tiff.h ${libtiff_SOURCE_DIR}/libtiff/tiffio.h
    ${libtiff_BINARY_DIR}/libtiff/tiffconf.h ${libtiff_BINARY_DIR}/libtiff/tiffvers.h
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libtiff_cpp)
install(FILES ${tl_expected_SOURCE_DIR}/include/tl/expected.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libtiff_cpp/tl)
install(FILES ${span_lite_SOURCE_DIR}/include/nonstd/span.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/libtiff_cpp/nonstd)
install(TARGETS libtiff_cpp libtiff_cpp_c EXPORT libtiff_cpp-targets)
install(EXPORT libtiff_cpp-targets NAMESPACE libtiff_cpp:: DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/libtiff_cpp)
install(FILES cmake/libtiff_cpp-config.cmake DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/libtiff_cpp)

enable_testing()
add_executable(tiff_test test/tiff_test.cpp)
target_link_libraries(tiff_test PRIVATE libtiff_cpp)
target_compile_definitions(tiff_test PRIVATE IMAGES="${libtiff_SOURCE_DIR}/test/images")
if(MINGW) # else code in the libstdc++ DLL does not see the test's operator new
    target_link_options(tiff_test PRIVATE -static)
endif()
add_test(NAME tiff_test COMMAND tiff_test)
# What libtiff prints on stderr when a program sets no handlers.
set_tests_properties(tiff_test PROPERTIES FAIL_REGULAR_EXPRESSION "TIFF.*: ")
