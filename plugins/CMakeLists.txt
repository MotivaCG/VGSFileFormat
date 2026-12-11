# Integrations with host applications, built on the decoder.
#
#   vgsbridge/    the native half: a library that plays captures ahead of a host's playhead,
#                 the closed component free-software integrations (GPL ones) load
#   blender/      the Blender add-on that loads it, and the .zip that installs both
#   houdini/      the Houdini plugin: an HDK object and SOP with the same player inside,
#                 built when a Houdini installation is found
#   unreal/       the Unreal Engine plugin, assembled with the bridge beside it; Unreal
#                 itself builds it, inside the project that uses it
#   3dsmax/       the 3ds Max plugin: a VGS Capture object drawn by its own viewport
#                 renderer, built when a 3ds Max SDK is found
#
# The line between the two is the licence line. The add-on is Python written against
# Blender's API and is GPL, as everything written against that API is; the library holds
# the decoder and ships under the decoder's own terms. plugins/README.md says more.

include(${CMAKE_SOURCE_DIR}/cmake/VGSPluginsVersion.cmake) # VGS_PLUGINS_VERSION, the VGS Editor's

add_subdirectory(vgsbridge)
add_subdirectory(blender)
add_subdirectory(houdini)
add_subdirectory(unreal)
add_subdirectory(3dsmax)
