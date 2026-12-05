project(jamesdsp-wrapper LANGUAGES CXX)

file(GLOB_RECURSE SOURCE_FILES CONFIGURE_DEPENDS
        ${CMAKE_CURRENT_LIST_DIR}/*.cpp ${CMAKE_CURRENT_LIST_DIR}/*.h)

add_library(
        jamesdsp-wrapper
        SHARED
        ${SOURCE_FILES}
)

find_library(
        log-lib
        log
)

# FGSBass is part of this wrapper and uses C++17 (atomics and constexpr data).
target_compile_features(jamesdsp-wrapper PRIVATE cxx_std_17)

# JamesDspWrapper.h includes "fgsbass/FgsBassProcessor.h".
# Since this CMake file is included() by the top-level CMakeLists.txt,
# use CMAKE_CURRENT_LIST_DIR (this file's directory), not
# CMAKE_CURRENT_SOURCE_DIR (the top-level cpp directory).
target_include_directories(jamesdsp-wrapper PUBLIC
        ${CMAKE_CURRENT_LIST_DIR}
        ${CMAKE_CURRENT_LIST_DIR}/fgsbass
        ${CMAKE_CURRENT_SOURCE_DIR}/libjamesdsp/Main/libjamesdsp/jni/jamesdsp/jdsp
        ${CMAKE_CURRENT_SOURCE_DIR}/libjdspimptoolbox/main
        ${CMAKE_CURRENT_SOURCE_DIR}/libcrashlytics-connector
)

target_link_libraries(
        jamesdsp-wrapper
        jdspimprestoolbox
        crashlytics-connector
        jamesdsp
        ${log-lib}
)
