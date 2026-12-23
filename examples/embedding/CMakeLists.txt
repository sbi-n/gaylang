cmake_minimum_required(VERSION 3.25)
project(game C CXX) # gay-lang itself is C++

add_subdirectory(../.. gaylang)

add_executable(game main.c)
target_link_libraries(game PRIVATE gaylang::gaylang)
if (MSVC)
    target_compile_options(game PRIVATE /utf-8)
endif ()
