cmake_minimum_required(VERSION 3.25)
project(gay_lang CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if (NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release)
endif ()

add_executable(gay_lang
        main.cpp

        support/numeric.cpp
        support/utf8.cpp

        source/diagnostic.cpp
        source/source_file.cpp

        compiler/builtins.cpp
        compiler/compiler.cpp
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
        compiler/codegen/emitter.cpp
        compiler/codegen/register_allocator.cpp

        bytecode/constant.cpp
        bytecode/disassembler.cpp

        library/bits.cpp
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

        cli/command_line.cpp
        cli/repl.cpp
        cli/report.cpp
        cli/terminal.cpp
)

target_include_directories(gay_lang PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
if (MSVC)
    target_compile_options(gay_lang PRIVATE /MP /W4 /wd4458 /utf-8) # 4458: a variable with the name of a member
    target_link_options(gay_lang PRIVATE /STACK:8388608) # as much as other systems give
    target_sources(gay_lang PRIVATE cli/windows.manifest) # makes arguments and file names UTF-8
else ()
    target_compile_options(gay_lang PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
endif ()
# The program should run without the runtime of Visual C++.
set_target_properties(gay_lang PROPERTIES MSVC_RUNTIME_LIBRARY MultiThreaded)

install(TARGETS gay_lang DESTINATION .)

option(GAY_GC_STRESS "Collect garbage at every opportunity, to find bugs in the collector" OFF)
if (GAY_GC_STRESS)
    target_compile_definitions(gay_lang PRIVATE GAY_GC_STRESS)
endif ()

enable_testing()
find_package(Python3 COMPONENTS Interpreter)
if (Python3_FOUND)
    add_test(NAME cases
            COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/run.py $<TARGET_FILE:gay_lang>)
    add_test(NAME cases_native
            COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/run.py $<TARGET_FILE:gay_lang> --native)
endif ()
