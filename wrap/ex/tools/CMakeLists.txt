# The file dialogs (tinyfiledialogs) are in this directory
add_executable(imgw_cli imgw_cli.c tinyfiledialogs.c)

target_include_directories(imgw_cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(imgw_cli PRIVATE imgw)

if (WIN32)
    target_link_libraries(imgw_cli PRIVATE comdlg32)
endif()

# The self test of the library
add_executable(imgw_test imgw_test.c)
target_link_libraries(imgw_test PRIVATE imgw)
