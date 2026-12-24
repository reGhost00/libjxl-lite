# cmake_minimum_required(VERSION 4.0)


if (NOT WPL_FEATURE_DETECTED)
    include(CheckCSourceCompiles)

    # ---- SIMD 特性检测 ----
    # 探针用真实编译器编译（含 Android NDK 交叉编译器），通过即认为可用。
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        set(CMAKE_REQUIRED_FLAGS "-msse2")
    endif()
    check_c_source_compiles("
    #include <emmintrin.h>
    int main(void) {
        __m128i a = _mm_setzero_si128();
        return _mm_cvtsi128_si32(a);
    }" WPL_HAVE_SSE2)
    set(CMAKE_REQUIRED_FLAGS "")

    set(CMAKE_REQUIRED_FLAGS "-msse4.1")
    check_c_source_compiles("
    #include <smmintrin.h>
    int main(void) {
        __m128i a = _mm_cvtepi8_epi32(_mm_cvtsi32_si128(0));
        return _mm_cvtsi128_si32(a);
    }" WPL_HAVE_SSE41)
    set(CMAKE_REQUIRED_FLAGS "")

    set(CMAKE_REQUIRED_FLAGS "-mavx2")
    check_c_source_compiles("
    #include <immintrin.h>
    int main(void) {
        __m256i a = _mm256_setzero_si256();
        return _mm256_extract_epi32(a, 0);
    }" WPL_HAVE_AVX2)
    set(CMAKE_REQUIRED_FLAGS "")

    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm" AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "64")
        set(CMAKE_REQUIRED_FLAGS "-mfpu=neon")
    endif()
    check_c_source_compiles("
    #include <arm_neon.h>
    int main(void) {
        int32x4_t a = vdupq_n_s32(0);
        return vgetq_lane_s32(a, 0);
    }" WPL_HAVE_NEON)
    set(CMAKE_REQUIRED_FLAGS "")
    set(WPL_FEATURE_DETECTED ON CACHE INTERNAL "Feature detection completed")
endif()

if (CMAKE_C_COMPILER_ID MATCHES "Clang")
    # Clang 会忽略 #pragma GCC target，SSE4.1/AVX2 这样的高基线段会在默认 target 下
    # 编译失败；SSE2 是 x86_64 基线，保留即可。
    set(WPL_HAVE_SSE41 "")
    set(WPL_HAVE_AVX2 "")
endif()

file(GLOB WPL_SRCS *.c)

add_library(webplite STATIC ${WPL_SRCS})
target_include_directories(webplite PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(webplite PRIVATE ${JXLW_COMM_INCLUDE})
# target_compile_definitions(webplite PRIVATE ${WPL_ARGS})
# SIMD 检测结果以 PRIVATE 宏注入源码：#if defined(WPL_HAVE_SSE2) 门控，
# 源码内用 #pragma GCC target 逐段启用，不抬高整个库的编译基线。
set(WPL_SIMD_DETECTED "")
foreach(feature SSE2 SSE41 AVX2 NEON)
    if(WPL_HAVE_${feature})
        target_compile_definitions(webplite PRIVATE WPL_HAVE_${feature})
        list(APPEND WPL_SIMD_DETECTED ${feature})
        if(NEON AND CMAKE_SYSTEM_PROCESSOR MATCHES "^arm" AND NOT CMAKE_SYSTEM_PROCESSOR MATCHES "64")
            # 32 位 ARM 的 NEON 需要编译期 -mfpu=neon（pragma 无法启用）
            target_compile_options(webplite PRIVATE -mfpu=neon)
        endif()
    endif()
endforeach()

if(WPL_SIMD_DETECTED)
    message(STATUS "libwebplite: SIMD enabled: ${WPL_SIMD_DETECTED}")
else()
    message(STATUS "libwebplite: no SIMD backend, C reference implementation")
endif()

# ---- 内存池：和 jxlw / imgw 共用同一个内存池 ----
if(JXLW_MEMORY_POOL_TARGET)
    target_link_libraries(webplite PRIVATE ${JXLW_MEMORY_POOL_TARGET})
    message(STATUS "libwebplite: memory pool enabled (${JXLW_MEMORY_POOL_TARGET})")
endif()

# ---- debug：分配跟踪 + 引用计数泄漏检查 ----
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_compile_definitions(webplite PRIVATE WPL_DEBUG)
    target_sources(webplite PRIVATE "${JXLW_COMM_INCLUDE}/sc_map.c")
endif()

if (WIN32)
    target_compile_definitions(webplite PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
endif()
