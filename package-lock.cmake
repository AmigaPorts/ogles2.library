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
  GIT_TAG fad7b278b4b9b793bd0cc95d36951eb830b62b1c
  GITHUB_REPOSITORY AmigaPorts/nvidia.card
  DOWNLOAD_ONLY YES
)

# The 68k shader compiler is shared by the GLES2 and GLES3 runtimes.
CPMDeclarePackage(GM206Compiler
  NAME GM206Compiler
  VERSION 1.2.0
  URL https://github.com/AmigaPorts/ogles2.library/releases/download/gm206glslc-1.2.0/gm206glslc-amigaos.tar.xz
  URL_HASH SHA256=54aabd598327f48616b2a5eda766eeb02d6c1fd6150fa71ab7a9d392e8c8d9cc
  DOWNLOAD_ONLY YES
)

# Shared Picasso96 provider ABI
CPMDeclarePackage(rtg3d.library
  GIT_TAG d9e88761dec78a557327f75c4eba5feac60de1a0
  GITHUB_REPOSITORY AmigaPorts/rtg3d.library
  EXCLUDE_FROM_ALL YES
)
