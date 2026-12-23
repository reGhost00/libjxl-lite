# rpmalloc static library used by jxlw / imgw / wpl when
# JXLW_BUILD_WITH_RPMALLOC is enabled.

cmake_minimum_required(VERSION 3.15)

add_library(rpmalloc STATIC ${CMAKE_CURRENT_SOURCE_DIR}/rpmalloc.c)
set_target_properties(rpmalloc PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON)
target_include_directories(rpmalloc PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# 只导出 rpmalloc/rpfree/rprealloc 等接口，不覆盖系统的 malloc/free。
target_compile_definitions(rpmalloc PRIVATE ENABLE_OVERRIDE=0)
