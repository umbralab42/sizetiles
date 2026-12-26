cmake_minimum_required(VERSION 3.20)
project(SizeTiles CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

add_compile_definitions(UNICODE _UNICODE _HAS_EXCEPTIONS=0 _WIN32_WINNT=0x0A00 WINVER=0x0A00)
add_compile_options($<$<COMPILE_LANGUAGE:CXX>:/utf-8> $<$<COMPILE_LANGUAGE:CXX>:/W4> $<$<COMPILE_LANGUAGE:CXX>:/GR-> $<$<COMPILE_LANGUAGE:CXX>:/sdl> $<$<COMPILE_LANGUAGE:CXX>:/guard:cf> $<$<COMPILE_LANGUAGE:CXX>:/Gw>
    $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/GL>)

# DEPENDENTLOADFLAG 0x800: load DLLs from System32 only, never from the folder of the exe.
add_link_options(/guard:cf $<$<EQUAL:${CMAKE_SIZEOF_VOID_P},8>:/CETCOMPAT> /DEPENDENTLOADFLAG:0x800)

add_library(core OBJECT src/core.cpp src/mft.cpp src/walk.cpp src/treemap.cpp)

add_executable(dvtests tests/tests.cpp $<TARGET_OBJECTS:core>)
target_link_options(dvtests PRIVATE $<$<CONFIG:Release>:/LTCG>)

if(EXISTS "${CMAKE_SOURCE_DIR}/src/main.cpp")
    add_executable(SizeTiles WIN32 src/main.cpp src/shellops.cpp res/app.rc res/app.manifest $<TARGET_OBJECTS:core>)
    target_compile_options(core PRIVATE $<$<CONFIG:Release>:/O1>)
    target_compile_options(SizeTiles PRIVATE $<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/O1>)
    target_link_libraries(SizeTiles PRIVATE d2d1 dwrite dwmapi comctl32 shell32 ole32 advapi32 delayimp)
    target_link_options(SizeTiles PRIVATE $<$<CONFIG:Release>:/LTCG /OPT:REF /OPT:ICF /INCREMENTAL:NO>
        /DELAYLOAD:d2d1.dll /DELAYLOAD:dwrite.dll /DELAYLOAD:dwmapi.dll)
    if(CMAKE_SIZEOF_VOID_P EQUAL 4)
        target_link_options(SizeTiles PRIVATE /LARGEADDRESSAWARE)
    endif()
endif()
