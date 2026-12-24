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
else()
    set(IMGW_ARGS SPNG_STATIC SPNG_USE_MINIZ)
endif()

if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    list(APPEND IMGW_ARGS IMGW_DEBUG)
endif()
file(GLOB IMGW_SRCS "./srcs/*.c")
add_library(imgw STATIC ${IMGW_SRCS} ${JXLW_COMM_SRCS})
target_compile_definitions(imgw PRIVATE ${IMGW_ARGS})

if (WIN32 AND JXLW_FORCE_STD_CALL)
    target_compile_definitions(imgw PUBLIC IMGW_API_STDCALL)
endif()
if(JXLW_MEMORY_POOL_TARGET)
    target_link_libraries(imgw PRIVATE jxlw webplite ${JXLW_MEMORY_POOL_TARGET})
else()
    target_link_libraries(imgw PRIVATE jxlw webplite)
endif()
target_include_directories(imgw PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(imgw PRIVATE ${JXLW_COMM_INCLUDE})
