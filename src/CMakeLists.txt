# Copyright (c) Microsoft Corporation.
# Licensed under the MIT License.
cmake_minimum_required(VERSION 3.14)
include(FetchContent)

file(GLOB SRC CONFIGURE_DEPENDS *.cpp)
file(GLOB INC ../include/*.h ../include/*.hpp ../interface/*.h *.h *.hpp)
file(GLOB INL ../include/*.inl *.inl)

file(GLOB_RECURSE EXTERNAL_INC ../external/*.h ../external/*.hpp)

add_library(d3d11on12 STATIC ${SRC} ${INC} ${INL} ${EXTERNAL_INC})

if (CMAKE_VERSION VERSION_GREATER 3.16)
	target_precompile_headers(d3d11on12 PRIVATE ../include/pch.hpp)
endif()

FetchContent_Declare(
    d3d12translationlayer
    GIT_REPOSITORY https://github.com/microsoft/D3D12TranslationLayer.git
    GIT_TAG        master
)
FetchContent_MakeAvailable(d3d12translationlayer)

FetchContent_Declare(
    pixevents
    GIT_REPOSITORY https://github.com/microsoft/PixEvents.git
    GIT_TAG        main
)
FetchContent_GetProperties(pixevents)
if(NOT pixevents_POPULATED)
    FetchContent_Populate(pixevents)
endif()

target_sources(d3d11on12 PRIVATE scorpi_pixevents_stub.cpp)
target_compile_definitions(d3d11on12 PRIVATE
    PIX_EVENTS_STATIC_LIBRARY
    WIN32_LEAN_AND_MEAN
    SCORPI_D3D11ON12_STATIC)
target_include_directories(d3d11on12 PRIVATE
    ${pixevents_SOURCE_DIR}/include)

target_include_directories(d3d12translationlayer PUBLIC
    ${pixevents_SOURCE_DIR}/include)
target_include_directories(d3d12translationlayer_wdk PUBLIC
    ${pixevents_SOURCE_DIR}/include)

target_link_libraries(d3d11on12 d3d12translationlayer_wdk)
target_include_directories(d3d11on12
    PRIVATE ../include
    PRIVATE ../external
    PRIVATE ../../scorpi-gpu-protocol/include
    PUBLIC ../interface
    PRIVATE ./)
source_group(Inlines FILES ${INL})
source_group("Header Files\\External" FILES ${EXTERNAL_INC})
