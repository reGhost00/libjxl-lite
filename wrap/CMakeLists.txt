#
#   jxlw
#   a small unified image codec for JPEG and JPEG XL
#   with an stb_image like api
#
# The library wraps libjxl (JXL) and lib/jpegli (JPEG) behind a single pure C
# API. See jxlw.h for the public interface.

if(WIN32)
    set(JXLW_ARGS WIN32_LEAN_AND_MEAN NOMINMAX)
else()
    set(JXLW_ARGS)
endif()

set(CMAKE_C_STANDARD 23)
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND JXLW_ARGS JXLW_DEBUG)
endif()

set(JXLW_MEMORY_POOL_TARGET "")

if (JXLW_BUILD_WITH_HOARD)
    add_compile_definitions(JXLW_BUILD_WITH_HOARD)
    add_subdirectory(comm/slim)
    set(JXLW_MEMORY_POOL_TARGET slim)
elseif (JXLW_BUILD_WITH_RPMALLOC)
    add_compile_definitions(JXLW_BUILD_WITH_RPMALLOC)
    add_subdirectory(comm/alloc)
    set(JXLW_MEMORY_POOL_TARGET rpmalloc)
endif()

file(GLOB JXLW_SRCS "./srcs/*.c" "./srcs/*.cc")

add_library(jxlw STATIC ${JXLW_SRCS})
target_compile_definitions(jxlw PRIVATE ${JXLW_ARGS})
# The calling convention is part of the public api, the users have to use the
# same one, otherwise the declaration and the definition do not match.
if (WIN32 AND JXLW_FORCE_STD_CALL)
    target_compile_definitions(jxlw PUBLIC JXLW_API_STDCALL)
endif()
# The public header lives in this directory.
target_include_directories(jxlw PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# target_link_libraries(jxlw PUBLIC jxl)
# target_link_libraries(jxlw PRIVATE jxl jpegli-static jxl_threads)

if (JXLW_MEMORY_POOL_TARGET)
    target_include_directories(jxlw PRIVATE ${JXLW_COMM_INCLUDE})
    target_link_libraries(jxlw PRIVATE jxl jpegli-static jxl_threads ${JXLW_MEMORY_POOL_TARGET})
else()
    target_link_libraries(jxlw PRIVATE jxl jpegli-static jxl_threads)
endif()

if (JXLW_BUILD_WITH_EXTRA)
    add_subdirectory(comm/wpl)
    add_subdirectory(imgw)
endif()

if (JXLW_BUILD_WITH_TOOLS)
    add_subdirectory(tools)
endif()
