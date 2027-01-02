# quickjs-ng core engine and the isolated mini-app runner (docs/mini-apps.md).
# Plain C/C++, no Qt, and no quickjs-libc (std, os, bjson) compiled in.
set(QJS_DIR ${CMAKE_SOURCE_DIR}/third_party/quickjs)
add_library(qjs STATIC
 ${QJS_DIR}/dtoa.c
 ${QJS_DIR}/libregexp.c
 ${QJS_DIR}/libunicode.c
 ${QJS_DIR}/quickjs.c)
target_include_directories(qjs PUBLIC ${QJS_DIR})
set_target_properties(qjs PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS ON
 POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(qjs PRIVATE QUICKJS_NG_BUILD _GNU_SOURCE)
if(WIN32)
 target_compile_definitions(qjs PRIVATE WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0601)
 if(MSVC)
  target_compile_options(qjs PRIVATE /experimental:c11atomics /wd4018 /wd4061 /wd4100 /wd4200
   /wd4242 /wd4244 /wd4245 /wd4267 /wd4388 /wd4389 /wd4456 /wd4457 /wd4710 /wd4711 /wd4820
   /wd4996 /wd5045)
 endif()
else()
 target_compile_options(qjs PRIVATE -funsigned-char -Wno-implicit-fallthrough -Wno-sign-compare
  -Wno-missing-field-initializers -Wno-unused-parameter -Wno-unused-but-set-variable
  -Wno-unused-result)
 target_link_libraries(qjs PUBLIC m ${CMAKE_DL_LIBS} Threads::Threads)
endif()

add_library(appbox STATIC
 src/engine.cpp
 src/pipe.cpp
 src/sandbox_probe.cpp)
if(APPLE)
 target_sources(appbox PRIVATE src/sandbox_macos.cpp src/sandbox_posix_child.cpp)
elseif(WIN32)
 target_sources(appbox PRIVATE src/sandbox_windows.cpp)
 target_compile_definitions(appbox PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
 target_link_libraries(appbox PUBLIC userenv advapi32 ws2_32)
else()
 target_sources(appbox PRIVATE src/sandbox_linux.cpp src/sandbox_posix_child.cpp)
endif()
target_include_directories(appbox PUBLIC include)
target_compile_features(appbox PUBLIC cxx_std_20)
set_target_properties(appbox PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(appbox PUBLIC qjs bmclient)
if(MSVC)
 target_compile_options(appbox PRIVATE /utf-8 /FI "${CMAKE_SOURCE_DIR}/src/msvc_ssize_t.h")
endif()
