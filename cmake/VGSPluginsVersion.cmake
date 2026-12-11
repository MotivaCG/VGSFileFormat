# The plugins' version: the VGS Editor's, which they ship with (VERSION_NAME in
# editor/licensemanagement.h), so one number is bumped for the editor, the installer and every
# plugin. The Blender manifest and the Unreal .uplugin files get it written in when they are
# assembled; the version in their sources is not used.
#
# Sets VGS_PLUGINS_VERSION ("1.2.1"). Included by plugins/CMakeLists.txt and
# cmake/VGSInstallers.cmake.

set(_vgs_version_header "${CMAKE_SOURCE_DIR}/editor/licensemanagement.h")
file(STRINGS "${_vgs_version_header}" _vgs_version_line
     REGEX "^#define[ \t]+VERSION_NAME[ \t]+\"v[0-9.]+\"")
string(REGEX MATCH "[0-9]+[.][0-9]+[.][0-9]+" VGS_PLUGINS_VERSION "${_vgs_version_line}")
if(NOT VGS_PLUGINS_VERSION)
  message(FATAL_ERROR "VERSION_NAME not found in ${_vgs_version_header}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_vgs_version_header}")

# Writes `source` to `output` with the value of its `key` replaced by VGS_PLUGINS_VERSION:
# `pattern` matches the whole key-value text, `replacement` is what goes in its place.
function(vgs_versioned_copy source output pattern replacement)
  file(READ "${source}" _content)
  string(REGEX MATCH "${pattern}" _found "${_content}")
  if(NOT _found)
    message(FATAL_ERROR "No version to replace in ${source}")
  endif()
  string(REGEX REPLACE "${pattern}" "${replacement}" _content "${_content}")
  file(CONFIGURE OUTPUT "${output}" CONTENT "${_content}" @ONLY)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${source}")
endfunction()
