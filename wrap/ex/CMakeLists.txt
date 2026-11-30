#
#   imgw
#   a small unified image codec for JPEG, JPEG XL, PNG and QOI
#   with an stb_image like api
#
# The library wraps libjxl (JXL), lib/jpegli (JPEG), spng (PNG) and qoi (QOI)
# behind a single pure C API. See img.h for the public interface.

# option(IMGW_USE_MINIZ "the png backend uses the vendored miniz instead of the system zlib" ON)

if(WIN32)
    set(IMGW_ARGS WIN32_LEAN_AND_MEAN NOMINMAX SPNG_STATIC SPNG_USE_MINIZ)
    if (IMGW_USE_STD_CALL)
        list(APPEND IMGW_ARGS IMGW_API_STDCALL)
    endif()
else()
    set(IMGW_ARGS SPNG_STATIC SPNG_USE_MINIZ)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND IMGW_ARGS IMGW_DEBUG)
endif()

file(GLOB IMGW_SRCS "./srcs/*.c" "./srcs/libs/*.c")

add_library(imgw STATIC ${IMGW_SRCS})
target_compile_definitions(imgw PRIVATE ${IMGW_ARGS})


# The vendored libraries have a lot of unused static functions
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    set_source_files_properties(srcs/fallback.c srcs/libs/spng.c srcs/libs/miniz.c srcs/libs/cter.c PROPERTIES COMPILE_OPTIONS "-Wno-unused-function")
endif()

# The public header lives in this directory.
target_include_directories(imgw PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# The third party headers (spng.h, qoi.h, stb_image.h, miniz.h) live in ./libs.
target_include_directories(imgw PRIVATE  ${CMAKE_CURRENT_SOURCE_DIR}/srcs ${CMAKE_CURRENT_SOURCE_DIR}/srcs/libs ${CMAKE_CURRENT_SOURCE_DIR}/..)
# # The jxl / jpeg backend is built on top of the wrap library (jxlw.h).
# target_include_directories(imgw PRIVATE )
target_link_libraries(imgw PRIVATE jxlw)

# The self test of the library and the command line tool
add_subdirectory(tools)
