# SPDX-License-Identifier: GPL-3.0-or-later
# Standalone host test of the HTTP/1 framer:
#   cmake -S drivers/network/http/tests -B <build> && ctest --test-dir <build>
cmake_minimum_required(VERSION 3.16)
project(http_frame_tests C)
enable_testing()

add_executable(http_frame_test frame_test.c ../frame.c)
target_include_directories(http_frame_test PRIVATE ..)
set_target_properties(http_frame_test PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(http_frame_test PRIVATE -Wall -Wextra -Werror -fsanitize=address,undefined -fno-omit-frame-pointer)
    target_link_options(http_frame_test PRIVATE -fsanitize=address,undefined)
endif()

add_test(NAME http_frame COMMAND http_frame_test)
set_tests_properties(http_frame PROPERTIES TIMEOUT 30)
