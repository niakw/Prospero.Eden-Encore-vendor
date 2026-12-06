# SPDX-FileCopyrightText: Copyright 2026 Eden Emulator Project
# SPDX-License-Identifier: GPL-3.0-or-later

# SPDX-FileCopyrightText: 2018 yuzu Emulator Project
# SPDX-License-Identifier: GPL-2.0-or-later

add_executable(tests
    common/flat_allocator.cpp
    common/bit_field.cpp
    common/cityhash.cpp
    common/container_hash.cpp
    common/fibers.cpp
    common/host_memory.cpp
    common/param_package.cpp
    common/range_map.cpp
    common/ring_buffer.cpp
    common/scratch_buffer.cpp
    common/undefined_fix.cpp
    common/unique_function.cpp
    core/core_timing.cpp
    core/internal_network/network.cpp
    video_core/memory_tracker.cpp
    input_common/calibration_configuration_job.cpp
)

create_target_directory_groups(tests)

target_link_libraries(tests PRIVATE common core input_common video_core)
target_link_libraries(tests PRIVATE ${PLATFORM_LIBRARIES} Catch2::Catch2WithMain Threads::Threads)

add_test(NAME tests COMMAND tests)

# Real GPU query scan regression, using the existing host test target.
# Checked shaders are test-only; the shipping pipeline has three bindings.
if (NOT PS5_NATIVE)
    target_sources(tests PRIVATE video_core/query_prefix_scan.cpp video_core/query_copy.cpp)
    if (HAIKUOS)
        set(QUERY_SCAN_GLSLANG glslang)
    else()
        find_program(QUERY_SCAN_GLSLANG NAMES glslangValidator REQUIRED)
    endif()
    set(QUERY_SCAN_SHADER_DIR "${CMAKE_CURRENT_BINARY_DIR}/query_scan_shaders")
    set(QUERY_SCAN_HOST_SHADERS "${CMAKE_CURRENT_SOURCE_DIR}/../video_core/host_shaders")
    foreach(QUERY_SCAN_SHADER IN ITEMS queries_prefix_scan_sum queries_prefix_scan_sum_nosubgroups)
        string(TOUPPER ${QUERY_SCAN_SHADER}_CHECKED_SPV QUERY_SCAN_VARIABLE)
        set(QUERY_SCAN_HEADER "${QUERY_SCAN_SHADER_DIR}/${QUERY_SCAN_SHADER}_checked_spv.h")
        add_custom_command(
            OUTPUT "${QUERY_SCAN_HEADER}"
            COMMAND ${CMAKE_COMMAND} -E make_directory "${QUERY_SCAN_SHADER_DIR}"
            COMMAND "${QUERY_SCAN_GLSLANG}" -V -DQUERY_SCAN_CHECK_BOUNDS
                    --variable-name ${QUERY_SCAN_VARIABLE} -o "${QUERY_SCAN_HEADER}"
                    "${QUERY_SCAN_HOST_SHADERS}/${QUERY_SCAN_SHADER}.comp" --target-env spirv1.3
            MAIN_DEPENDENCY "${QUERY_SCAN_HOST_SHADERS}/${QUERY_SCAN_SHADER}.comp"
            DEPENDS "${QUERY_SCAN_HOST_SHADERS}/queries_prefix_scan_common.glsl"
            VERBATIM
        )
        target_sources(tests PRIVATE "${QUERY_SCAN_HEADER}")
    endforeach()
    target_include_directories(tests PRIVATE "${QUERY_SCAN_SHADER_DIR}")
endif()

# needed for vma
if (NOT MSVC)
    target_compile_options(tests PRIVATE
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-conversion>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-variable>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-unused-parameter>
        $<$<COMPILE_LANGUAGE:C,CXX>:-Wno-missing-field-initializers>)
endif()
