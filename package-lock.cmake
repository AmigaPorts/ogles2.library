# CPM Package Lock
# This file should be committed to version control

# CPMLicenses.cmake
CPMDeclarePackage(CPMLicenses.cmake
  VERSION 0.0.4
  GITHUB_REPOSITORY TheLartians/CPMLicenses.cmake
)
# Common CMake additions for Amiga
CPMDeclarePackage(CMakeAmigaCommon
  GIT_TAG 1.0.9
  GITHUB_REPOSITORY AmigaPorts/cmake-amiga-common-library
)
# Programmable GTX 960 SDK used by the 68k frontend
CPMDeclarePackage(NvidiaProgramSDK
  NAME NvidiaProgramSDK
  GIT_TAG 2a6b8d8a5d162bd145c050204755b2c8d131594e
  GITHUB_REPOSITORY AmigaPorts/nvidia.card
  DOWNLOAD_ONLY YES
)

# The 68k shader compiler is shared by the GLES2 and GLES3 runtimes.
CPMDeclarePackage(GM206Compiler
  NAME GM206Compiler
  VERSION 1.0.0
  URL https://github.com/AmigaPorts/ogles2.library/releases/download/gm206glslc-1.0.0/gm206glslc-amigaos.tar.xz
  URL_HASH SHA256=583158441c472acc01554f5c563bb1b4d9d370fb40b2326b33a8b95135ad1b1a
  DOWNLOAD_ONLY YES
)
