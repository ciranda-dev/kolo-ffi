cmake_minimum_required(VERSION 3.25)

find_package(cmake-napi REQUIRED PATHS node_modules/cmake-napi)

project(kolo_node C)

find_program(go go REQUIRED)

napi_arch(arch)
napi_platform(platform)

if(arch STREQUAL "x64")
  set(goarch amd64)
else()
  set(goarch ${arch})
endif()

if(APPLE AND CMAKE_OSX_DEPLOYMENT_TARGET)
  set(kolo_go_env "CGO_CFLAGS=-O2 -g -mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}" "CGO_LDFLAGS=-mmacosx-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
endif()

file(GLOB kolo_go_sources CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/../*.go")
set(kolo_go_depends ${kolo_go_sources} "${CMAKE_CURRENT_SOURCE_DIR}/../go.mod" "${CMAKE_CURRENT_SOURCE_DIR}/../go.sum")

if(WIN32)
  # cgo needs a MinGW compiler, so on Windows Go builds a DLL that the addon, built by clang-cl, loads on first use from
  # the folder next to it (cmake-napi's delay-load hook looks there).
  if(goarch STREQUAL "amd64")
    set(mingw x86_64-w64-mingw32)
  else()
    set(mingw aarch64-w64-mingw32)
  endif()

  find_program(kolo_cgo_cc NAMES ${mingw}-clang ${mingw}-gcc REQUIRED)
  find_program(kolo_dlltool NAMES ${mingw}-dlltool REQUIRED)

  set(kolo_library "${CMAKE_CURRENT_BINARY_DIR}/libkolo.dll")
  set(kolo_import "${CMAKE_CURRENT_BINARY_DIR}/libkolo.lib")

  add_custom_command(
    OUTPUT "${kolo_library}" "${kolo_import}" "${CMAKE_CURRENT_BINARY_DIR}/libkolo.h"
    COMMAND
      ${CMAKE_COMMAND} -E env CGO_ENABLED=1 CC=${kolo_cgo_cc} GOOS=windows GOARCH=${goarch}
      # Quoted for the go command and again for the linker, so a folder with spaces stays one argument.
      ${go} build -buildmode=c-shared -trimpath "-ldflags=-extldflags \"'-Wl,--output-def,${CMAKE_CURRENT_BINARY_DIR}/libkolo.def'\"" -o "${kolo_library}" .
    COMMAND
      # The linker's .def file has no LIBRARY line, so the DLL's name is given here, or the addon imports a nameless DLL.
      ${kolo_dlltool} -D libkolo.dll -d "${CMAKE_CURRENT_BINARY_DIR}/libkolo.def" -l "${kolo_import}"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.."
    DEPENDS ${kolo_go_depends}
    VERBATIM
  )

  add_custom_target(libkolo DEPENDS "${kolo_library}" "${kolo_import}")

  add_library(kolo SHARED IMPORTED)

  set_target_properties(
    kolo
    PROPERTIES
    IMPORTED_LOCATION "${kolo_library}"
    IMPORTED_IMPLIB "${kolo_import}"
  )

  add_napi_module(kolo_node INSTALL TARGET kolo)

  target_link_options(${kolo_node} PUBLIC /DELAYLOAD:libkolo.dll)

  set(kolo_link kolo)
else()
  set(kolo_library "${CMAKE_CURRENT_BINARY_DIR}/libkolo.a")

  add_custom_command(
    OUTPUT "${kolo_library}" "${CMAKE_CURRENT_BINARY_DIR}/libkolo.h"
    COMMAND
      ${CMAKE_COMMAND} -E env CGO_ENABLED=1 ${kolo_go_env} GOOS=${platform} GOARCH=${goarch}
      ${go} build -buildmode=c-archive -trimpath -o "${kolo_library}" .
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/.."
    DEPENDS ${kolo_go_depends}
    VERBATIM
  )

  add_custom_target(libkolo DEPENDS "${kolo_library}")

  add_napi_module(kolo_node)

  set(kolo_link "${kolo_library}")
endif()

add_dependencies(${kolo_node} libkolo)

target_sources(
  ${kolo_node}
  PRIVATE
    binding.c
)

target_compile_definitions(
  ${kolo_node}
  PRIVATE
    NAPI_VERSION=8
)

target_include_directories(
  ${kolo_node}
  PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
)

target_link_libraries(
  ${kolo_node}
  PUBLIC
    ${kolo_link}
)

if(APPLE)
  target_link_libraries(
    ${kolo_node}
    PUBLIC
      "-framework CoreFoundation"
      "-framework Security"
  )
elseif(LINUX)
  target_link_libraries(
    ${kolo_node}
    PUBLIC
      pthread
  )
endif()
