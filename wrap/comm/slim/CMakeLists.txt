# CMake integration for the slim, embeddable Hoard allocator.
#
# Drop-in usage from another project:
#
#   add_subdirectory(third_party/hoard-slim)
#   target_link_libraries(my_app PRIVATE HoardSlim::HoardSlim)
#
# ...or copy the four files (alloc.h, srcs/hoard_core.h, srcs/hoard_core.cc,
# srcs/<platform>.cc) straight into your own tree and add them to your
# target. Nothing outside those files is required.

cmake_minimum_required(VERSION 3.15)
project(hoard_slim LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

file(GLOB HOARD_SLIM_SRC "srcs/*.cc")

add_library(slim STATIC ${HOARD_SLIM_SRC})

if(APPLE)
  target_compile_definitions(slim PRIVATE SLIM_PLATFORM_DARWIN)
elseif(WIN32)
  target_compile_definitions(slim PRIVATE SLIM_PLATFORM_WINDOW)
else()
  target_compile_definitions(slim PRIVATE SLIM_PLATFORM_LINUX)
endif()

target_include_directories(slim PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# The allocator's hot path lives in templates; it wants aggressive inlining.
target_compile_options(slim PRIVATE -ftemplate-depth=1024)

