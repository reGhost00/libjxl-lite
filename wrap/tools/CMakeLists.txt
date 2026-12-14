#
#   jxlw.convert
#   this is a simple converter for jxlw
#   usage:
#       jxlw.convert [options] <input>
#       options:
#           -o, --output    the output file, by default the input name with the other extension
#           -q, --quality   Quality. 0(lossless, default), 1(lowest) .. 5(highest)
#           -h, --help      print help message and exit
#   if no args provided, show window
find_package(FLTK REQUIRED)

add_executable(jxlw.convert main.cc ${JXLL_COMM_SRCS})

target_compile_definitions(jxlw.convert PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX SPNG_USE_MINIZ)

# 和 jxlw 库一样：Debug 构建打开内存泄漏检测
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    target_compile_definitions(jxlw.convert PRIVATE JXLW_DEBUG)
endif()

target_include_directories(jxlw.convert PRIVATE ${JXLL_COMM_INCLUDE} ${FLTK_INCLUDE_DIR})

target_link_libraries(jxlw.convert PRIVATE jxlw slim ${FLTK_LIBRARIES})

# The third party headers are included directly, they have unused functions.
# if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
set_source_files_properties(main.cc PROPERTIES COMPILE_OPTIONS "-Wno-unused-function")
# endif()

if (WIN32)
    target_link_libraries(jxlw.convert PRIVATE comdlg32)
endif()
