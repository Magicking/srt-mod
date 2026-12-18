cmake_minimum_required(VERSION 3.13)

project(srt-mod C CXX)

option(SRT_MOD_SYSTEM_SRT "link the system libsrt instead of building a static one" OFF)
option(SRT_MOD_BUILD_MODULE "build the norns Lua module" ON)
option(SRT_MOD_BUILD_TESTS "build host test programs" OFF)

# libsrt is built from source, static, without encryption (=> no OpenSSL):
# the only C/C++ dependency srt-mod adds to norns.
set(SRT_GIT_TAG "v1.5.7" CACHE STRING "libsrt release tag")
set(SRT_GIT_REPOSITORY "https://github.com/Haivision/srt.git" CACHE STRING "libsrt repository")
set(SRT_MOD_LUA_PKG "lua-5.3;lua5.3;lua53" CACHE STRING "pkg-config names to try for Lua")

set(CMAKE_CXX_STANDARD 11)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(MOD_OUTPUT_PATH "${CMAKE_BINARY_DIR}/${CMAKE_PROJECT_NAME}")
set(MOD_INSTALL_PATH "/home/we/dust/code/${CMAKE_PROJECT_NAME}")

find_package(Threads REQUIRED)
find_package(PkgConfig REQUIRED)

#
# libsrt
#
if(SRT_MOD_SYSTEM_SRT)
  pkg_check_modules(SRT REQUIRED srt)
  set(SRT_INCLUDE_DIRS_USED ${SRT_INCLUDE_DIRS})
  set(SRT_LIBRARIES_USED ${SRT_LINK_LIBRARIES})
else()
  include(ExternalProject)
  set(SRT_PREFIX "${CMAKE_BINARY_DIR}/libsrt")
  set(SRT_STATIC_LIB "${SRT_PREFIX}/lib/${CMAKE_STATIC_LIBRARY_PREFIX}srt${CMAKE_STATIC_LIBRARY_SUFFIX}")
  set(SRT_CMAKE_ARGS
    -DCMAKE_INSTALL_PREFIX=${SRT_PREFIX}
    -DCMAKE_INSTALL_LIBDIR=lib
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER}
    -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
    -DENABLE_ENCRYPTION=OFF
    -DENABLE_APPS=OFF
    -DENABLE_SHARED=OFF
    -DENABLE_STATIC=ON
    -DENABLE_BONDING=OFF
    -DENABLE_UNITTESTS=OFF
    -DENABLE_HEAVY_LOGGING=OFF
    -DENABLE_SHOW_PROJECT_CONFIG=OFF
  )
  if(CMAKE_TOOLCHAIN_FILE)
    list(APPEND SRT_CMAKE_ARGS -DCMAKE_TOOLCHAIN_FILE=${CMAKE_TOOLCHAIN_FILE})
  endif()
  ExternalProject_Add(libsrt
    GIT_REPOSITORY ${SRT_GIT_REPOSITORY}
    GIT_TAG ${SRT_GIT_TAG}
    GIT_SHALLOW TRUE
    CMAKE_ARGS ${SRT_CMAKE_ARGS}
    BUILD_BYPRODUCTS ${SRT_STATIC_LIB}
    UPDATE_COMMAND ""
  )
  file(MAKE_DIRECTORY "${SRT_PREFIX}/include")
  set(SRT_INCLUDE_DIRS_USED "${SRT_PREFIX}/include")
  set(SRT_LIBRARIES_USED ${SRT_STATIC_LIB})
endif()

#
# protocol/codec core: no dependencies beyond libsrt and pthreads
#
add_library(srtmod_core STATIC
  src/h264_enc.cpp
  src/lpcm.cpp
  src/ts_mux.cpp
  src/stream_sender.cpp
)
target_include_directories(srtmod_core PUBLIC src ${SRT_INCLUDE_DIRS_USED})
target_link_libraries(srtmod_core PUBLIC ${SRT_LIBRARIES_USED} Threads::Threads)
target_compile_options(srtmod_core PRIVATE -Wall -Wextra)
if(NOT SRT_MOD_SYSTEM_SRT)
  add_dependencies(srtmod_core libsrt)
endif()

#
# norns Lua module
#
if(SRT_MOD_BUILD_MODULE)
  pkg_search_module(LUA REQUIRED ${SRT_MOD_LUA_PKG})
  pkg_check_modules(JACK REQUIRED jack)
  pkg_check_modules(CAIRO REQUIRED cairo)

  add_library(lua-extension MODULE
    src/srt_mod.cpp
    src/srt_mod_audio.cpp
  )
  set_target_properties(lua-extension PROPERTIES
    PREFIX ""                 # strip `lib` prefix
    OUTPUT_NAME "srt_mod"
    CXX_VISIBILITY_PRESET hidden
  )
  target_include_directories(lua-extension PRIVATE
    ${LUA_INCLUDE_DIRS}
    ${JACK_INCLUDE_DIRS}
    ${CAIRO_INCLUDE_DIRS}
  )
  target_compile_options(lua-extension PRIVATE -Wall -Wextra)
  target_link_options(lua-extension PRIVATE $<$<CONFIG:Release>:-s>)
  # Lua, cairo and the matron symbols come from the host process (matron);
  # libsrt is linked in statically and its symbols are kept private.
  target_link_libraries(lua-extension PRIVATE
    srtmod_core
    ${JACK_LINK_LIBRARIES}
    ${CMAKE_DL_LIBS}
    -Wl,--exclude-libs,ALL
  )

  add_custom_target(copy-mod ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_SOURCE_DIR}/mod ${MOD_OUTPUT_PATH}
  )
  add_custom_target(copy-extension ALL
    COMMAND ${CMAKE_COMMAND} -E make_directory "${MOD_OUTPUT_PATH}/lib"
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:lua-extension> "${MOD_OUTPUT_PATH}/lib/"
    DEPENDS lua-extension
  )
  add_dependencies(copy-extension copy-mod)

  add_custom_target(install-zip
    COMMAND ${CMAKE_COMMAND} -E tar "cfv" "${MOD_OUTPUT_PATH}.zip" --format=zip "${CMAKE_PROJECT_NAME}"
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
  )
  add_dependencies(install-zip copy-extension)

  add_custom_target(install-dust
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${MOD_OUTPUT_PATH} ${MOD_INSTALL_PATH}
  )
  add_dependencies(install-dust copy-extension)
endif()

#
# host tests
#
if(SRT_MOD_BUILD_TESTS)
  add_executable(encode_file tests/encode_file.cpp)
  target_link_libraries(encode_file PRIVATE srtmod_core)
  add_executable(stream_fake tests/stream_fake.cpp)
  target_link_libraries(stream_fake PRIVATE srtmod_core)
  if(SRT_MOD_BUILD_MODULE)
    add_executable(demo_emulator tests/demo_emulator.cpp)
    target_include_directories(demo_emulator PRIVATE ${CAIRO_INCLUDE_DIRS})
    target_link_libraries(demo_emulator PRIVATE srtmod_core ${CAIRO_LINK_LIBRARIES})
  endif()
  if(SRT_MOD_BUILD_MODULE)
    # stand-in for matron's screen_context_get_primary(), for loading the
    # module into a plain Lua interpreter
    add_library(matron_shim SHARED tests/matron_shim.c)
    set_target_properties(matron_shim PROPERTIES PREFIX "")
    target_include_directories(matron_shim PRIVATE ${CAIRO_INCLUDE_DIRS} ${LUA_INCLUDE_DIRS})
    target_link_libraries(matron_shim PRIVATE ${CAIRO_LINK_LIBRARIES})
  endif()
endif()
