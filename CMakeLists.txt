cmake_minimum_required(VERSION 3.25)
project(gay_lang CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (PROJECT_IS_TOP_LEVEL)
    if (NOT CMAKE_BUILD_TYPE)
        set(CMAKE_BUILD_TYPE Release)
    endif ()
    # The program should run without the runtime of Visual C++.
    set(CMAKE_MSVC_RUNTIME_LIBRARY MultiThreaded)
endif ()

# The language itself
add_library(gay_core OBJECT
        support/numeric.cpp
        support/terminal.cpp
        support/utf8.cpp

        source/diagnostic.cpp
        source/source_file.cpp

        compiler/builtins.cpp
        compiler/compiler.cpp
        compiler/compiler_host.cpp
        compiler/syntax/lexer.cpp
        compiler/syntax/parser.cpp
        compiler/syntax/parser_attributes.cpp
        compiler/syntax/parser_expressions.cpp
        compiler/syntax/parser_statements.cpp
        compiler/syntax/parser_types.cpp
        compiler/semantic/resolver.cpp
        compiler/semantic/symbol.cpp
        compiler/types/checker_calls.cpp
        compiler/types/checker_classes.cpp
        compiler/types/checker_expressions.cpp
        compiler/types/checker_functions.cpp
        compiler/types/checker_statements.cpp
        compiler/types/checker_tables.cpp
        compiler/types/inference.cpp
        compiler/types/narrowing.cpp
        compiler/types/subtyping.cpp
        compiler/types/template_types.cpp
        compiler/types/type.cpp
        compiler/types/type_expansion.cpp
        compiler/types/type_operators.cpp
        compiler/types/type_printer.cpp
        compiler/types/type_resolver.cpp
        compiler/types/utility_types.cpp
        compiler/ir/inliner.cpp
        compiler/ir/ir.cpp
        compiler/ir/lowering.cpp
        compiler/ir/lowering_classes.cpp
        compiler/ir/optimizer.cpp
        compiler/ir/type_guards.cpp
        compiler/codegen/emitter.cpp
        compiler/codegen/register_allocator.cpp

        bytecode/constant.cpp
        bytecode/disassembler.cpp

        library/bits.cpp
        library/buffers.cpp
        library/global_functions.cpp
        library/library.cpp
        library/math.cpp
        library/strings.cpp
        library/tables.cpp

        vm/arguments.cpp
        vm/heap.cpp
        vm/inspect.cpp
        vm/instance.cpp
        vm/native_support.cpp
        vm/object.cpp
        vm/pool.cpp
        vm/table.cpp
        vm/type_guard.cpp
        vm/value.cpp
        vm/vm.cpp

        native/analysis.cpp
        native/arm64_assembler.cpp
        native/assembler.cpp
        native/code_memory.cpp
        native/function_compiler.cpp
        native/function_compiler_tables.cpp
        native/function_compiler_values.cpp
        native/layout.cpp
        native/native_code.cpp
        native/x64_assembler.cpp
)
target_include_directories(gay_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
set_target_properties(gay_core PROPERTIES
        POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if (MSVC)
    target_compile_options(gay_core PUBLIC /MP /W4 /wd4458 /utf-8) # 4458: a variable with the name of a member
else ()
    target_compile_options(gay_core PUBLIC -Wall -Wextra -Wno-missing-field-initializers)
endif ()

option(GAY_GC_STRESS "Collect garbage at every opportunity, to find bugs in the collector" OFF)
if (GAY_GC_STRESS)
    target_compile_definitions(gay_core PUBLIC GAY_GC_STRESS)
endif ()

# The library for other programs
add_library(gaylang embedding/gaylang.cpp)
add_library(gaylang::gaylang ALIAS gaylang)
target_link_libraries(gaylang PRIVATE gay_core)
target_include_directories(gaylang PUBLIC include)
set_target_properties(gaylang PROPERTIES
        POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)
if (BUILD_SHARED_LIBS)
    target_compile_definitions(gaylang PUBLIC GAY_SHARED)
endif ()

if (NOT PROJECT_IS_TOP_LEVEL)
    return()
endif ()

# The program
add_executable(gay_lang main.cpp cli/command_line.cpp cli/repl.cpp)
target_link_libraries(gay_lang PRIVATE gay_core)
if (MSVC)
    target_link_options(gay_lang PRIVATE /STACK:8388608) # as much as other systems give
    target_sources(gay_lang PRIVATE cli/windows.manifest) # makes arguments and file names UTF-8
endif ()
install(TARGETS gay_lang DESTINATION .)

enable_testing()
enable_language(C) # for the example, which also shows that the interface is C
add_executable(embedding_test tests/embedding.cpp)
add_executable(embedding_example examples/embedding/main.c)
foreach (target embedding_test embedding_example)
    target_link_libraries(${target} PRIVATE gaylang::gaylang)
    if (MSVC)
        target_compile_options(${target} PRIVATE /utf-8)
    endif ()
endforeach ()
add_test(NAME embedding COMMAND embedding_test)
add_test(NAME embedding_example
        COMMAND embedding_example ${CMAKE_CURRENT_SOURCE_DIR}/examples/embedding/rules.gay)
find_package(Python3 COMPONENTS Interpreter)
if (Python3_FOUND)
    add_test(NAME cases
            COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/run.py $<TARGET_FILE:gay_lang>)
    add_test(NAME cases_native
            COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/run.py $<TARGET_FILE:gay_lang> --native)
endif ()
