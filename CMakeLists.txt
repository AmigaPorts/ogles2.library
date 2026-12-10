# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.14)
project(ogles2.library VERSION 1.3 LANGUAGES C ASM)

set(CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")
include(CPM-init)
if(NOT TARGET rtg3d)
    CPMGetPackage(rtg3d.library)
endif()

find_package(Python3 REQUIRED COMPONENTS Interpreter)
include(NvidiaProgram)
find_path(INTEL_PROGRAM_INCLUDE_DIR intelgfx/program.h)
find_library(INTEL_PROGRAM_LIBRARY intelgfx_program HINTS "${INTEL_PROGRAM_INCLUDE_DIR}/../lib")
option(OGLES2_BUILD_TESTS "Build AmigaOS ABI and smoke tests" ON)

if(CMAKE_INSTALL_PREFIX_INITIALIZED_TO_DEFAULT)
    set(CMAKE_INSTALL_PREFIX "${PROJECT_SOURCE_DIR}/install" CACHE PATH "Install path" FORCE)
endif()

sfdc(sfd/ogles2_lib.sfd)
target_include_directories(ogles2 INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/include ${CMAKE_CURRENT_BINARY_DIR}/gen/include)

set(ogles2_generated "${CMAKE_CURRENT_BINARY_DIR}/gen")
set(ogles2_sources
    ogles2/library.c ogles2/log.c ogles2/context.c ogles2/nvidia_target.c ogles2/nvidia_batch.c ogles2/nvidia_draw.c ogles2/nvidia_compiler.c ogles2/nvidia_cache.c ogles2/device.c ogles2/runtime.c
    ogles2/state.c ogles2/display.c ogles2/job.c ogles2/frame.c ogles2/program.c
    ogles2/draw.c ogles2/v3dp.c ogles2/blake3.c ogles2/texture.c ogles2/buffer.c
    ogles2/compiler.c ogles2/etc1.c ogles2/fbo.c ogles2/copy.c ogles2/share.c ogles2/debug.c
)
if(INTEL_PROGRAM_INCLUDE_DIR AND INTEL_PROGRAM_LIBRARY)
    list(APPEND ogles2_sources ogles2/intel_program.c)
endif()
if(TARGET rtg3d)
    list(APPEND ogles2_sources ogles2/rtg_draw.c ogles2/rtg_owner.c ogles2/rtg_program.c)
endif()
set(ogles2_outputs
    include/libraries/ogles2_dispatch.h include/proto/ogles2.h ogles2/ogles2_api.h
    ogles2/dispatch_table.c ogles2/stubs.c client/agl_gen.c client/procaddr.c tests/abi_layout.c
)
list(TRANSFORM ogles2_outputs PREPEND "${ogles2_generated}/")

add_custom_command(OUTPUT ${ogles2_outputs}
    COMMAND "${Python3_EXECUTABLE}" gen/gen_ogles2.py --out "${ogles2_generated}" --impl-dir ogles2
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
    DEPENDS gen/gen_ogles2.py gen/api.txt gen/agl.txt gen/abi_order.txt gen/khronos/gl.xml ${ogles2_sources}
    VERBATIM)
add_custom_target(ogles2_generate DEPENDS ${ogles2_outputs})
add_dependencies(ogles2 ogles2_generate)

set(ogles2_cpu -m68020 -m68881 -mcrt=clib2)
if(CMAKE_C_COMPILER_ID STREQUAL "GNU" AND CMAKE_C_COMPILER_VERSION VERSION_LESS 7)
    list(APPEND ogles2_cpu -fbbb=abcfhilmnprsz0)
endif()
add_library(ogles2_v3dcore STATIC
    v3dcore/hw/v3d_assembler.c v3dcore/hw/v3d_clbuf.c v3dcore/hw/v3d_commands.c
    v3dcore/hw/v3d_context.c v3dcore/hw/v3d_device.c v3dcore/hw/v3d_frame.c
    v3dcore/hw/v3d_hw.c v3dcore/hw/v3d_mem_allocvec.c v3dcore/hw/v3d_submit_timeout.c
    v3dcore/hw/v3d_texture.c v3dcore/hw/v3d_debug.c v3dcore/hw/v3d_gpu_lock.c v3dcore/hw/v3d_tfu.c)
target_compile_definitions(ogles2_v3dcore PRIVATE MGLV3D_NO_LOGGING)
set_source_files_properties(v3dcore/hw/v3d_debug.c PROPERTIES COMPILE_DEFINITIONS DEBUG)
target_include_directories(ogles2_v3dcore PRIVATE v3dcore/include)
target_compile_options(ogles2_v3dcore PRIVATE ${ogles2_cpu} -O2 -fno-strict-aliasing
    -fno-builtin-cos -fno-builtin-sin -finline-functions -save-temps=obj)

add_executable(ogles2_resident ogles2/start.s ${ogles2_sources}
    "${ogles2_generated}/ogles2/dispatch_table.c" "${ogles2_generated}/ogles2/stubs.c")
# The resident supplies its own C primitives. Its byte loops must not call themselves.
set_source_files_properties(ogles2/runtime.c PROPERTIES COMPILE_OPTIONS -ffreestanding)
add_dependencies(ogles2_resident ogles2_generate ogles2)
set_target_properties(ogles2_resident PROPERTIES OUTPUT_NAME "ogles2.library.debug")
target_include_directories(ogles2_resident PRIVATE include ogles2 v3dcore/include v3dcore/hw
    "${ogles2_generated}/include" "${ogles2_generated}/ogles2")
target_compile_options(ogles2_resident PRIVATE ${ogles2_cpu} -O2 -fno-strict-aliasing
    "$<$<COMPILE_LANGUAGE:C>:-save-temps=obj>")
target_link_options(ogles2_resident PRIVATE ${ogles2_cpu} -nostdlib -nostartfiles -nodefaultlibs
    "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/ogles2.library.map")
target_link_libraries(ogles2_resident PRIVATE rtg3d ogles2 ogles2_v3dcore ogles_nvidia_program gcc)
if(INTEL_PROGRAM_INCLUDE_DIR AND INTEL_PROGRAM_LIBRARY)
    target_compile_definitions(ogles2_resident PRIVATE OGLES2_HAVE_INTEL)
    target_include_directories(ogles2_resident PRIVATE "${INTEL_PROGRAM_INCLUDE_DIR}")
    target_link_libraries(ogles2_resident PRIVATE "${INTEL_PROGRAM_LIBRARY}")
endif()

if(TARGET rtg3d)
    target_compile_definitions(ogles2_resident PRIVATE OGLES2_HAVE_RTG3D)
endif()

set(ogles2_binary "${CMAKE_CURRENT_BINARY_DIR}/Libs/ogles2.library")
add_custom_command(OUTPUT "${ogles2_binary}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/Libs"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/check_fpconv.py"
        "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/ogles2_resident.dir"
        "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/ogles2_v3dcore.dir"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/gen/verify_table.py"
        "$<TARGET_FILE:ogles2_resident>" "${CMAKE_CURRENT_SOURCE_DIR}/gen/abi_order.txt"
    COMMAND "${CMAKE_STRIP}" -o "${ogles2_binary}" "$<TARGET_FILE:ogles2_resident>"
    DEPENDS ogles2_resident tools/check_fpconv.py gen/verify_table.py gen/abi_order.txt
    VERBATIM)
add_custom_target(ogles2.library ALL DEPENDS "${ogles2_binary}")

# The upstream release ships its 68k Mesa shader compiler alongside the library.
set(ogles2_archive "${PROJECT_SOURCE_DIR}/release/dist/ogles2-1.3.3.lha")
set(ogles2_payload "${CMAKE_CURRENT_BINARY_DIR}/release")
set(ogles2_compiler "${ogles2_payload}/ogles2/Libs/v3dglslc")
set(ogles2_mesa_notices "${ogles2_payload}/ogles2/licences/Mesa")
add_custom_command(OUTPUT "${ogles2_compiler}" "${ogles2_mesa_notices}/ReadMe"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${ogles2_payload}"
    COMMAND "${CMAKE_COMMAND}" -E chdir "${ogles2_payload}"
        "${CMAKE_COMMAND}" -E tar xf "${ogles2_archive}" ogles2/Libs/v3dglslc ogles2/licences/Mesa
    DEPENDS "${ogles2_archive}"
    VERBATIM)
add_custom_target(ogles2_pi_compiler ALL DEPENDS "${ogles2_compiler}" "${ogles2_mesa_notices}/ReadMe")

add_library(ogles2_client STATIC client/ogles2_open.c client/agl.c client/lvo.s
    "${ogles2_generated}/client/agl_gen.c" "${ogles2_generated}/client/procaddr.c")
add_dependencies(ogles2_client ogles2_generate)
set_target_properties(ogles2_client PROPERTIES OUTPUT_NAME ogles2)
target_include_directories(ogles2_client PUBLIC include "${ogles2_generated}/include")
target_compile_options(ogles2_client PRIVATE ${ogles2_cpu} -O2 -fno-strict-aliasing)

add_executable(OGLES2Log cmd/OGLES2Log.c)
target_link_options(OGLES2Log PRIVATE ${ogles2_cpu})
target_compile_options(OGLES2Log PRIVATE ${ogles2_cpu})
target_link_libraries(OGLES2Log PRIVATE ogles2_client)

if(OGLES2_BUILD_TESTS)
    add_executable(ogles2_runtime_fill tests/runtime/fill.c ogles2/runtime.c)
    target_compile_options(ogles2_runtime_fill PRIVATE ${ogles2_cpu} -O2 -fno-strict-aliasing)
    target_link_options(ogles2_runtime_fill PRIVATE ${ogles2_cpu})
    add_executable(ogles2_abi_layout "${ogles2_generated}/tests/abi_layout.c")
    add_executable(ogles2_abi_probe tests/abi_probe/abi_probe.c)
    add_executable(ogles2_smoke tests/smoke/smoke.c)
    foreach(target ogles2_abi_layout ogles2_abi_probe ogles2_smoke)
        target_compile_options(${target} PRIVATE ${ogles2_cpu})
        target_link_options(${target} PRIVATE ${ogles2_cpu})
        target_link_libraries(${target} PRIVATE ogles2_client)
    endforeach()
endif()

CPMGetPackage(GM206Compiler)
install(PROGRAMS "${ogles2_binary}" "${ogles2_compiler}" "${GM206Compiler_SOURCE_DIR}/Libs/gm206glslc" DESTINATION Libs)
install(DIRECTORY "${GM206Compiler_SOURCE_DIR}/licences/" DESTINATION Developer/ogles2/licences/gm206glslc)
install(TARGETS OGLES2Log RUNTIME DESTINATION C)
install(TARGETS ogles2_client ARCHIVE DESTINATION SDK/lib)
install(FILES sfd/ogles2_lib.sfd DESTINATION Developer/sfd)
install(DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/include/" DESTINATION Developer/include)
install(FILES sfd/ogles2_lib.sfd DESTINATION SDK/sfd)
install(DIRECTORY include/ "${ogles2_generated}/include/" DESTINATION SDK/include)
install(FILES release/ogles2.doc DESTINATION SDK/doc)
install(FILES release/GettingStarted.txt DESTINATION Developer/ogles2)
install(FILES LICENSE DESTINATION Developer/ogles2)
install(DIRECTORY licences/ DESTINATION Developer/ogles2/licences)
install(DIRECTORY "${ogles2_mesa_notices}" DESTINATION Developer/ogles2/licences)



option(OGLES2_TEST_ORPHAN_POOL "Enable the isolated RTG3D orphan-pool candidate" ON)
target_compile_definitions(ogles2_resident PRIVATE OGLES2_RTG_ORPHAN_POOL=$<BOOL:${OGLES2_TEST_ORPHAN_POOL}>)

add_executable(RTGDepthCheck tests/rtg_depth.c)
target_compile_options(RTGDepthCheck PRIVATE ${ogles2_cpu})
target_link_options(RTGDepthCheck PRIVATE ${ogles2_cpu})
target_link_libraries(RTGDepthCheck PRIVATE ogles2_client)

add_executable(RTGGLES2Check tests/rtg_owner.c)
target_compile_options(RTGGLES2Check PRIVATE ${ogles2_cpu})
target_link_options(RTGGLES2Check PRIVATE ${ogles2_cpu})
target_link_libraries(RTGGLES2Check PRIVATE rtg3d ogles2_client)

add_executable(RTGGLES2NamedPixels EXCLUDE_FROM_ALL tests/rtg_named_pixels.c)
target_compile_options(RTGGLES2NamedPixels PRIVATE ${ogles2_cpu})
target_link_options(RTGGLES2NamedPixels PRIVATE ${ogles2_cpu})
target_link_libraries(RTGGLES2NamedPixels PRIVATE ogles2_client)
