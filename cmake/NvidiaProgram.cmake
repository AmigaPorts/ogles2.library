# SPDX-License-Identifier: MIT
if(TARGET ogles_nvidia_program)
    return()
endif()

if(TARGET nvidia_program)
    add_library(ogles_nvidia_program ALIAS nvidia_program)
    return()
endif()

find_path(NVIDIA_SDK_INCLUDE_DIR nvidia/programmable.h DOC "nvidia.card programmable SDK headers")
find_library(NVIDIA_PROGRAM_LIBRARY nvidia_program HINTS "${NVIDIA_SDK_INCLUDE_DIR}/../lib")
if(NVIDIA_SDK_INCLUDE_DIR AND NVIDIA_PROGRAM_LIBRARY)
    include(CheckStructHasMember)
    function(check_nvidia_batch_sdk)
        set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
        set(CMAKE_REQUIRED_INCLUDES "${NVIDIA_SDK_INCLUDE_DIR}")
        unset(NVIDIA_HAS_BATCH_DRAW CACHE)
        check_struct_has_member("struct NvidiaProgramBatchDraw" index_count "nvidia/programmable.h"
            NVIDIA_HAS_BATCH_DRAW LANGUAGE C)
    endfunction()
    check_nvidia_batch_sdk()
    if(NVIDIA_HAS_BATCH_DRAW)
        add_library(ogles_nvidia_program STATIC IMPORTED GLOBAL)
        set_target_properties(ogles_nvidia_program PROPERTIES
            IMPORTED_LOCATION "${NVIDIA_PROGRAM_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${NVIDIA_SDK_INCLUDE_DIR}")
        return()
    endif()
endif()

# The parser is the only SDK object linked into a GLES Resident.
# The card's PCI drivers and hardware diagnostics run separately.
CPMGetPackage(NvidiaProgramSDK)
add_library(ogles_nvidia_program STATIC "${NvidiaProgramSDK_SOURCE_DIR}/src/program.c")
target_include_directories(ogles_nvidia_program PUBLIC "${NvidiaProgramSDK_SOURCE_DIR}/include")
target_compile_options(ogles_nvidia_program PRIVATE -Os -m68020 -ffreestanding -fno-builtin)
