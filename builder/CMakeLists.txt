cmake_minimum_required(VERSION 3.16)
project(cnxt_builder LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()


set(TP ${CMAKE_CURRENT_SOURCE_DIR}/third_party)

# ---------------------------------------------------------------- corto
file(GLOB CORTO_SRC ${TP}/corto/src/*.cpp)
add_library(corto STATIC ${CORTO_SRC})
target_include_directories(corto PUBLIC ${TP}/corto/include PRIVATE ${TP}/corto/include/corto)
if(NOT MSVC)
  target_compile_options(corto PRIVATE -w)
endif()

# ---------------------------------------------------------------- draco (decoder-only subset, see third_party/draco/README.txt)
file(GLOB_RECURSE DRACO_SRC ${TP}/draco/draco/*.cc)
add_library(draco_dec STATIC ${DRACO_SRC})
target_include_directories(draco_dec PUBLIC ${TP}/draco)
if(NOT MSVC)
  target_compile_options(draco_dec PRIVATE -w)
endif()

# ---------------------------------------------------------------- stb
add_library(thirdparty_misc STATIC
  ${CMAKE_CURRENT_SOURCE_DIR}/src/stb_impl.cpp)
target_include_directories(thirdparty_misc PUBLIC ${TP}/stb)
if(NOT MSVC)
  target_compile_options(thirdparty_misc PRIVATE -w)
endif()

# ---------------------------------------------------------------- cnxt
set(CNXT_SRC
  src/main.cpp
  src/platform.cpp
  src/obj_loader.cpp
  src/glb_loader.cpp
  src/image_io.cpp
  src/tiff_reader.cpp
  src/normalize.cpp
  src/textures.cpp
  src/jpeg.cpp
  src/partition.cpp
  src/node_mesh.cpp
  src/atlas.cpp
  src/corto_encode.cpp
  src/nxt_writer.cpp
  src/builder.cpp
  src/json.cpp
  src/texfill.cpp
)
add_executable(cnxt ${CNXT_SRC})
target_include_directories(cnxt PRIVATE src)
target_link_libraries(cnxt PRIVATE corto thirdparty_misc draco_dec)
find_package(Threads REQUIRED)
target_link_libraries(cnxt PRIVATE Threads::Threads)
if(MSVC)
  target_compile_options(cnxt PRIVATE /W3 /utf-8)
  target_compile_definitions(cnxt PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX WIN32_LEAN_AND_MEAN)
else()
  target_compile_options(cnxt PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()
# The JPEG transcoder's hand-written loops run slower when GCC auto-vectorizes the code around them.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
  set_source_files_properties(src/jpeg.cpp PROPERTIES COMPILE_OPTIONS "-fno-tree-vectorize")
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
  set(CNXT_AVX2_DEFAULT ON)
else()
  set(CNXT_AVX2_DEFAULT OFF)
endif()
option(CNXT_AVX2 "Build for x86-64 CPUs with AVX2/FMA/BMI2 (Haswell and newer)" ${CNXT_AVX2_DEFAULT})
if(CNXT_AVX2)
  if(MSVC AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(CNXT_ARCH_FLAG /clang:-march=x86-64-v3)
  elseif(MSVC)
    set(CNXT_ARCH_FLAG /arch:AVX2)
  else()
    set(CNXT_ARCH_FLAG -march=x86-64-v3)
  endif()
  foreach(t cnxt corto)
    target_compile_options(${t} PRIVATE ${CNXT_ARCH_FLAG})
  endforeach()
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_libraries(cnxt PRIVATE rt)
endif()
if(WIN32)
  target_link_libraries(cnxt PRIVATE psapi)
endif()
install(TARGETS cnxt RUNTIME DESTINATION bin)
