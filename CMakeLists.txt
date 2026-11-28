cmake_minimum_required(VERSION 3.20 FATAL_ERROR)

project(liveplusplus CXX)

# The Live++ SDK this wrapper builds against, downloaded from liveplusplus.tech on the first configure (or when the version changes).
set(LXX_SDK_VERSION "2.11.5")
set(LXX_SDK_SHA256 "9d80b4a0d1fcc0fb870d59255ff3510f5e9a8c0977e2da285c584c79aed4a1af")
set(LXX_CONFIGS "" CACHE STRING "Configurations that enable Live++, a list such as DebugLxx;ReleaseLxx; empty enables every configuration")
option(LXX_AUTOINIT "Force lxx/autoinit.h into every C++ translation unit of consumers, so a default agent starts at static initialization" ON)

set(LXX_SDK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/LivePP")
set(_lxx_have "")
if(EXISTS "${LXX_SDK_DIR}/API/x64/LPP_API_Version_x64_CPP.h")
    file(STRINGS "${LXX_SDK_DIR}/API/x64/LPP_API_Version_x64_CPP.h" _lxx_line REGEX "#define LPP_VERSION ")
    if(_lxx_line MATCHES "\"([0-9.]+)\"")
        set(_lxx_have "${CMAKE_MATCH_1}")
    endif()
endif()
if(NOT _lxx_have STREQUAL LXX_SDK_VERSION)
    if(EXISTS "${LXX_SDK_DIR}")
        # Another version: kept aside rather than deleted, since its Broker folder holds the user's global preferences.
        if(NOT _lxx_have)
            set(_lxx_have "unknown")
        endif()
        file(RENAME "${LXX_SDK_DIR}" "${LXX_SDK_DIR}_${_lxx_have}")
        message(STATUS "liveplusplus: moved the Live++ ${_lxx_have} SDK to ${LXX_SDK_DIR}_${_lxx_have}")
    endif()
    string(REPLACE "." "_" _lxx_tag "${LXX_SDK_VERSION}")
    set(_lxx_zip "${CMAKE_CURRENT_SOURCE_DIR}/third_party/LPP_${_lxx_tag}.zip")
    message(STATUS "liveplusplus: downloading Live++ ${LXX_SDK_VERSION}")
    file(DOWNLOAD "https://liveplusplus.tech/downloads/LPP_${_lxx_tag}.zip" "${_lxx_zip}" EXPECTED_HASH SHA256=${LXX_SDK_SHA256} STATUS _lxx_status)
    list(GET _lxx_status 0 _lxx_code)
    if(NOT _lxx_code EQUAL 0)
        file(REMOVE "${_lxx_zip}")
        message(FATAL_ERROR "liveplusplus: downloading Live++ ${LXX_SDK_VERSION} failed: ${_lxx_status}")
    endif()
    file(ARCHIVE_EXTRACT INPUT "${_lxx_zip}" DESTINATION "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
    file(REMOVE "${_lxx_zip}")
endif()

add_library(liveplusplus STATIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include/lxx/lxx.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/lxx/autoinit.h"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/lxx/lxx.cpp")
target_include_directories(liveplusplus PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include" "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
target_compile_features(liveplusplus PUBLIC cxx_std_17)

# Every per-config setting sits behind one condition, so any target linking liveplusplus gets Live++ exactly in the enabled configurations and nothing in the others.
if(LXX_CONFIGS)
    string(REPLACE ";" "," _lxx_list "${LXX_CONFIGS}")
    set(_lxx_on "$<CONFIG:${_lxx_list}>")
else()
    set(_lxx_on "1")
endif()
# The condition as a generator expression (1 or 0 per config), for consumers that record whether a build carries Live++.
set_target_properties(liveplusplus PROPERTIES LXX_ENABLED "${_lxx_on}" LXX_SDK_VERSION "${LXX_SDK_VERSION}" LXX_SDK_DIR "${LXX_SDK_DIR}")

target_compile_definitions(liveplusplus PUBLIC "$<${_lxx_on}:LPP_ENABLED>" "$<${_lxx_on}:LPP_PATH=\"${LXX_SDK_DIR}\">")
if(MSVC)
    target_compile_options(liveplusplus PUBLIC "$<${_lxx_on}:/Zi>" "$<${_lxx_on}:/Gm->")
    target_link_options(liveplusplus INTERFACE "$<${_lxx_on}:/FUNCTIONPADMIN>" "$<${_lxx_on}:/OPT:NOREF>" "$<${_lxx_on}:/OPT:NOICF>" "$<${_lxx_on}:/DEBUG:FULL>")
    if(LXX_AUTOINIT)
        target_compile_options(liveplusplus INTERFACE "$<$<AND:${_lxx_on},$<COMPILE_LANGUAGE:CXX>>:/FI${CMAKE_CURRENT_SOURCE_DIR}/include/lxx/autoinit.h>")
    endif()
endif()
