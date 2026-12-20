cmake_minimum_required(VERSION 3.14)

# MLang-native test suites.
# Runs .mla test files directly through the compiler in --tests mode.

if(NOT TARGET mlang)
    project(MLATestsNative)

    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)

    set(MLA_COMPILER "" CACHE FILEPATH "Path to mlang compiler executable")
    if(NOT MLA_COMPILER)
        find_program(MLA_COMPILER_FOUND mlang
            PATHS
                ${CMAKE_CURRENT_SOURCE_DIR}/../build
                ${CMAKE_CURRENT_SOURCE_DIR}/..
                /usr/local/bin
                /usr/bin
        )
        if(MLA_COMPILER_FOUND)
            set(MLA_COMPILER ${MLA_COMPILER_FOUND})
        else()
            message(FATAL_ERROR
                "Could not find mlang compiler. Specify -DMLA_COMPILER=/path/to/mlang")
        endif()
    endif()
    if(NOT EXISTS ${MLA_COMPILER})
        message(FATAL_ERROR "MLA compiler not found at: ${MLA_COMPILER}")
    endif()

    set(MLA_COMPILER_CMD ${MLA_COMPILER})
    set(MLANG_LIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/../build)
    enable_testing()
else()
    set(MLA_COMPILER_CMD $<TARGET_FILE:mlang>)
    set(MLANG_LIB_DIR ${CMAKE_BINARY_DIR})
endif()

option(BUILD_CPP_GTESTS "Build GoogleTest-based C++ compiler tests" ON)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    add_test(NAME mlang_freestanding_data_e2e
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/freestanding_data_e2e.py
            --compiler ${MLA_COMPILER_CMD} --stdlib ${MLANG_LIB_DIR})
    set_tests_properties(mlang_freestanding_data_e2e PROPERTIES LABELS "compiler;freestanding")
    add_test(NAME mlang_embedded_hardware_e2e
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/embedded_hardware_e2e.py
            --compiler ${MLA_COMPILER_CMD} --stdlib ${MLANG_LIB_DIR})
    set_tests_properties(mlang_embedded_hardware_e2e PROPERTIES LABELS "compiler;embedded")
    if(TARGET mlangd-mla)
        add_test(NAME mlang_lsp_hardware_builtins
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/lsp_mlangd-mla_hardware_builtins_transcript.py
                --mlangd ${MLANGD_MLA_OUTPUT})
        set_tests_properties(mlang_lsp_hardware_builtins PROPERTIES LABELS "lsp;embedded" TIMEOUT 60)
        add_test(NAME mlang_lsp_module_paths
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/lsp_mlangd-mla_module_paths_transcript.py
                --mlangd ${MLANGD_MLA_OUTPUT})
        set_tests_properties(mlang_lsp_module_paths PROPERTIES LABELS "lsp;modules" TIMEOUT 60)
        add_test(NAME mlang_lsp_const_specifiers
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/lsp_mlangd-mla_const_specifiers_transcript.py
                --mlangd ${MLANGD_MLA_OUTPUT})
        set_tests_properties(mlang_lsp_const_specifiers PROPERTIES LABELS "lsp;builtins" TIMEOUT 60)

        add_test(NAME mlang_lsp_cast_builtins
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/lsp_mlangd-mla_cast_builtins_transcript.py
                --mlangd ${MLANGD_MLA_OUTPUT})
        set_tests_properties(mlang_lsp_cast_builtins PROPERTIES LABELS "lsp;builtins" TIMEOUT 60)
    endif()
    add_test(NAME mlang_gtest_discovery
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_gtest_discovery.py)
    set_tests_properties(mlang_gtest_discovery PROPERTIES LABELS "bootstrap")
    add_test(NAME mlang_builtin_reference
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/check_builtin_reference.py)
    set_tests_properties(mlang_builtin_reference PROPERTIES LABELS "documentation")
    add_test(NAME mlang_version_file
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_version_file.py)
    add_test(NAME mlang_bump_release_version
        COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_bump_release_version.py)
    set_tests_properties(mlang_version_file mlang_bump_release_version PROPERTIES LABELS "bootstrap")
    if(UNIX)
        add_test(NAME mlang_llvm_tools
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_llvm_tools.py)
        set_tests_properties(mlang_llvm_tools PROPERTIES LABELS "bootstrap")
        add_test(NAME mlang_build_script
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_build_script.py)
        set_tests_properties(mlang_build_script PROPERTIES LABELS "bootstrap")
    endif()
endif()

if(TARGET mlang-config)
    add_test(NAME mlang_config_debugger_option
        COMMAND ${CMAKE_COMMAND}
            -DMLANG_CONFIG=$<TARGET_FILE:mlang-config>
            -DTEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/mlang_config_debugger_option
            -P ${CMAKE_CURRENT_SOURCE_DIR}/mlang_config_debugger_option.cmake)
    set_tests_properties(mlang_config_debugger_option PROPERTIES LABELS "bootstrap")
endif()

if(TARGET mladbg)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME mladbg_ui
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/mladbg_ui_test.py)
        set_tests_properties(mladbg_ui PROPERTIES LABELS "debugger")
    endif()
    add_test(NAME mladbg_help COMMAND mladbg --help)
    set_tests_properties(mladbg_help PROPERTIES LABELS "debugger")
    # Launching a debuggee requires ptrace/task_for_pid permission. Opt in on
    # hosts with LLDB Python bindings and process debugging enabled.
    option(MLADBG_INTEGRATION_TESTS "Run live LLDB/MLang debugger tests" OFF)
    if(MLADBG_INTEGRATION_TESTS AND Python3_Interpreter_FOUND)
        add_test(NAME mladbg_integration
            COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/mladbg_test.py
                --debugger $<TARGET_FILE:mladbg>
                --compiler $<TARGET_FILE:mlang>
                --source ${CMAKE_SOURCE_DIR}/examples/debugger.mla)
        set_tests_properties(mladbg_integration PROPERTIES LABELS "debugger" TIMEOUT 120)
    endif()
endif()

option(MLA_REGISTER_ALL_MLANG_SUITES
       "Register all *_tests.mla/test_*.mla as CTest suites"
       OFF)

if(MLA_REGISTER_ALL_MLANG_SUITES)
    file(GLOB MLA_TEST_FILES
        RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}
        "*_tests.mla"
        "test_*.mla"
    )
else()
    set(MLA_TEST_FILES
        "mla_tests.mla"
        "freestanding_data_tests.mla"
        "embedded_hardware_tests.mla"
        "std_atomic_float_tests.mla"
        "std_range_views_tests.mla"
        "std_log_json_tests.mla"
        "std_radio_tests.mla"
        "variadic_generic_tests.mla"
    )
endif()

list(SORT MLA_TEST_FILES)

if(MLA_TEST_FILES STREQUAL "")
    message(FATAL_ERROR "No MLang test suite files found")
endif()

foreach(test_file ${MLA_TEST_FILES})
    get_filename_component(suite_name ${test_file} NAME_WE)
    add_test(
        NAME mla_suite_${suite_name}
        COMMAND ${MLA_COMPILER_CMD}
                --tests
                ${CMAKE_CURRENT_SOURCE_DIR}/${test_file}
                -L ${MLANG_LIB_DIR}
                -lmlang_std
    )
    set_tests_properties(mla_suite_${suite_name}
        PROPERTIES
            LABELS "mla"
            WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    )
endforeach()

add_test(
    NAME mla_example_variadic_logging
    COMMAND ${MLA_COMPILER_CMD} --tests
            ${CMAKE_CURRENT_SOURCE_DIR}/../examples/variadic_logging_tests.mla
            -L ${MLANG_LIB_DIR} -lmlang_std
)
set_tests_properties(mla_example_variadic_logging PROPERTIES
    LABELS "mla"
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
)

add_custom_target(run_tests
    COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure -L mla
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    COMMENT "Running MLang-native test suites..."
)
if(TARGET mlang)
    add_dependencies(run_tests mlang)
endif()

# Native runtime test: the audio controller's worker pool must not change the
# mix. Links the static runtime directly, so only in the full source build.
if(TARGET mlang_std)
    add_executable(audio_render_pool_test audio_render_pool_test.c)
    target_link_libraries(audio_render_pool_test PRIVATE mlang_std)
    add_test(NAME audio_render_pool COMMAND audio_render_pool_test)
    set_tests_properties(audio_render_pool PROPERTIES LABELS "cpp")
endif()

if(BUILD_CPP_GTESTS)
    include(FetchContent)
    FetchContent_Declare(
        googletest
        URL https://github.com/google/googletest/archive/refs/tags/v1.14.0.zip
    )
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    add_executable(mla_tests mla_tests.cpp)
    target_compile_features(mla_tests PRIVATE cxx_std_17)
    target_include_directories(mla_tests PRIVATE ${CMAKE_SOURCE_DIR}/include)
    target_compile_definitions(mla_tests PRIVATE
        DEFAULT_COMPILER_PATH="$<TARGET_FILE:mlang>"
        DEFAULT_MLANG_LIB_DIR="${MLANG_LIB_DIR}"
    )
    target_link_libraries(mla_tests PRIVATE GTest::gtest GTest::gtest_main)

    if(TARGET mlang)
        add_dependencies(mla_tests mlang mlang_std)
    endif()

    include(GoogleTest)
    # The Linux build tree is transferred to a separate test runner. Discover
    # tests here so CTest does not need the builder's CMake module installation.
    gtest_discover_tests(mla_tests
        DISCOVERY_MODE POST_BUILD
        WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
        PROPERTIES
            LABELS "cpp"
            ENVIRONMENT "MLA_COMPILER=${MLA_COMPILER_CMD};MLANG_STDLIB_LIB_PATH=${MLANG_LIB_DIR}"
    )

    add_custom_target(run_cpp_tests
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure -L cpp
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        COMMENT "Running GoogleTest-based C++ compiler tests..."
    )
    add_dependencies(run_cpp_tests mla_tests)

    add_custom_target(run_all_tests
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
        WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
        COMMENT "Running all MLang and GoogleTest suites..."
    )
    add_dependencies(run_all_tests mla_tests)
    if(TARGET mlang)
        add_dependencies(run_all_tests mlang)
    endif()
endif()
