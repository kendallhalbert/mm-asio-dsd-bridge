# Locates the Steinberg ASIO SDK, which is licensed and never checked in.
#
# Search order:
#   1. ASIO_SDK_DIR (CMake variable, then environment variable)
#   2. third_party/asiosdk/ in the source tree
#
# The SDK root is the directory that contains common/asio.h.
#
# Result variables:
#   AsioSdk_FOUND
#   AsioSdk_ROOT_DIR
#   AsioSdk_INCLUDE_DIRS   common/ (asio.h, asiosys.h, iasiodrv.h)
#
# When the SDK is absent the build uses src/common/asio_defs.hpp, which
# declares the same types and constants.

set(_asio_sdk_hints "")
if(ASIO_SDK_DIR)
  list(APPEND _asio_sdk_hints "${ASIO_SDK_DIR}")
endif()
if(DEFINED ENV{ASIO_SDK_DIR} AND NOT "$ENV{ASIO_SDK_DIR}" STREQUAL "")
  file(TO_CMAKE_PATH "$ENV{ASIO_SDK_DIR}" _asio_sdk_env)
  list(APPEND _asio_sdk_hints "${_asio_sdk_env}")
endif()
list(APPEND _asio_sdk_hints "${CMAKE_SOURCE_DIR}/third_party/asiosdk")

find_path(AsioSdk_ROOT_DIR
  NAMES common/asio.h
  HINTS ${_asio_sdk_hints}
  NO_DEFAULT_PATH
  NO_CMAKE_FIND_ROOT_PATH
)

set(_asio_sdk_complete FALSE)
if(AsioSdk_ROOT_DIR
   AND EXISTS "${AsioSdk_ROOT_DIR}/common/asiosys.h"
   AND EXISTS "${AsioSdk_ROOT_DIR}/common/iasiodrv.h")
  set(_asio_sdk_complete TRUE)
endif()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(AsioSdk
  REQUIRED_VARS AsioSdk_ROOT_DIR _asio_sdk_complete
)

if(AsioSdk_FOUND)
  set(AsioSdk_INCLUDE_DIRS "${AsioSdk_ROOT_DIR}/common")
endif()
mark_as_advanced(AsioSdk_ROOT_DIR)
