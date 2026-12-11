# The 3ds Max plugin: a VGS Capture object that plays captures in the viewport with a splat
# renderer of its own, and hands renderers (Arnold) Max's native Gaussian splats.
#
#   <build>/plugins/3dsmax/<config>/VGS/                    an Autodesk application package
#       PackageContents.xml, Contents/vgs.dlo, licences
#   <build>/plugins/3dsmax/<config>/vgs-3dsmax-<version>-max<year>.zip   the same, to install
#
# Installing is copying VGS/ into an ApplicationPlugins folder: per user
# %APPDATA%\Autodesk\ApplicationPlugins, or for every user C:\ProgramData\Autodesk\ApplicationPlugins.
#
# A Max plugin is built for one Max release (2027 here: SDK API 29) and loads in that one
# only, so this needs its SDK: VGS_3DSMAX_SDK (the folder holding include/ and lib/), or
# else the newest "3ds Max <year> SDK/maxsdk" installed. Without one, the plugin is skipped.

set(VGS_3DSMAX_VERSION ${VGS_PLUGINS_VERSION}) # cmake/VGSPluginsVersion.cmake

set(VGS_3DSMAX_SDK "" CACHE PATH
    "3ds Max SDK to build the 3ds Max plugin against (the maxsdk folder); empty to find one")

set(sdk "${VGS_3DSMAX_SDK}")
if(NOT sdk OR NOT EXISTS "${sdk}/include/max.h")
  file(GLOB candidates "C:/Program Files/Autodesk/3ds Max 20* SDK/maxsdk")
  list(SORT candidates COMPARE NATURAL ORDER DESCENDING)
  set(sdk "")
  foreach(candidate IN LISTS candidates)
    if(EXISTS "${candidate}/include/max.h" AND EXISTS "${candidate}/lib/x64/Release/core.lib")
      set(sdk "${candidate}")
      break()
    endif()
  endforeach()
endif()
if(NOT sdk OR NOT MSVC)
  message(STATUS "3ds Max plugin skipped: no 3ds Max SDK found; set VGS_3DSMAX_SDK to build it")
  return()
endif()
set(VGS_3DSMAX_SDK "${sdk}")
string(REGEX MATCH "3ds Max ([0-9]+) SDK" _ "${sdk}")
set(max_year "${CMAKE_MATCH_1}")
if(NOT max_year)
  set(max_year 2027)
endif()
message(STATUS "3ds Max plugin: building against the ${max_year} SDK in ${sdk}")

# The decoder and the player, as the Houdini plugin compiles them: into a library of their
# own with this project's settings, on Max's C runtime (the DLL one, release in every
# configuration, as the SDK's libraries are).
vgs_core_quiet_vendor_sources()
add_library(vgsmax_player STATIC
    ${VGS_CORE_SHARED_SOURCES}
    ${CMAKE_SOURCE_DIR}/decoder/src/vgsdecoder.cpp
    ${CMAKE_SOURCE_DIR}/plugins/vgsbridge/src/vgsbridge.cpp
    ${CMAKE_SOURCE_DIR}/editor/packedchunk.cpp)
target_include_directories(vgsmax_player
    PUBLIC ${CMAKE_SOURCE_DIR}/plugins/vgsbridge/include
    PRIVATE ${CMAKE_SOURCE_DIR}/decoder/include ${CMAKE_SOURCE_DIR}/editor ${VGS_CORE_INCLUDE_DIRS})
target_compile_definitions(vgsmax_player PUBLIC VGSBRIDGE_STATIC)
set_target_properties(vgsmax_player PROPERTIES MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")
find_package(Threads REQUIRED)
target_link_libraries(vgsmax_player PUBLIC Threads::Threads)
vgs_apply_settings(vgsmax_player)
vgs_apply_cache_defaults(vgsmax_player)

add_library(vgs_3dsmax SHARED
    src/plugin.cpp
    src/plugin.h
    src/VGSCapture.cpp
    src/VGSCapture.h
    src/CaptureParams.cpp
    src/CaptureParams.h
    src/CapturePlayer.cpp
    src/CapturePlayer.h
    src/SplatRenderItem.cpp
    src/SplatRenderItem.h
    src/SplatShader.h
    src/BoxRenderItem.cpp
    src/BoxRenderItem.h
    src/NativePoints.cpp
    src/NativePoints.h
    src/RenderFilter.cpp
    src/RenderFilter.h
    src/SplatColour.cpp
    src/SplatColour.h
    src/InfoPanel.cpp
    src/InfoPanel.h
    src/VGSImport.cpp
    src/VGSTools.cpp
    src/logo.png
    src/resource.h
    src/vgs.def
    src/vgs.rc)
target_include_directories(vgs_3dsmax PRIVATE src "${sdk}/include")
target_link_directories(vgs_3dsmax PRIVATE "${sdk}/lib/x64/Release")
target_link_libraries(vgs_3dsmax PRIVATE vgsmax_player
    core geom gfx mesh maxutil maxscrpt paramblk2 bmm assetmanagement
    GraphicsDriver DataBridge GraphicsUtility DefaultRenderItems comctl32 gdiplus shlwapi)
# What the SDK's property sheets set (3dsmax.general.project.settings.common.props).
target_compile_definitions(vgs_3dsmax PRIVATE
    UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _ADESK_3DSMAX_WINDOWS_
    WINVER=0x0601 _WIN32_WINNT=0x0601 _WIN32_WINDOWS=0x0601 _WIN32_IE=0x0800 _WINDOWS
    _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE _SCL_SECURE_NO_DEPRECATE
    ISOLATION_AWARE_ENABLED=1 MODULE_NAME=vgs.dlo QT_NO_VERSION_TAGGING QT_NO_KEYWORDS)
target_compile_options(vgs_3dsmax PRIVATE /GR /Zm1000 /Zc:__cplusplus /Zc:lambda /Zc:inline /permissive- /utf-8)
set_target_properties(vgs_3dsmax PROPERTIES
    OUTPUT_NAME vgs
    SUFFIX .dlo
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED ON
    MSVC_RUNTIME_LIBRARY "MultiThreadedDLL")

set(stage ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/VGS)
set(zip ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/vgs-3dsmax-${VGS_3DSMAX_VERSION}-max${max_year}.zip)
set(plugin_license ${CMAKE_CURRENT_SOURCE_DIR}/LICENSE.md)
set(decoder_license ${CMAKE_SOURCE_DIR}/decoder/LICENSE.md)
configure_file(${CMAKE_CURRENT_SOURCE_DIR}/package/PackageContents.xml.in
               ${CMAKE_CURRENT_BINARY_DIR}/PackageContents.xml @ONLY)

add_custom_target(vgs_3dsmax_package ALL
    COMMAND ${CMAKE_COMMAND} -E remove_directory ${stage}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${stage}/Contents
    COMMAND ${CMAKE_COMMAND} -E copy ${CMAKE_CURRENT_BINARY_DIR}/PackageContents.xml ${stage}
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:vgs_3dsmax> ${stage}/Contents
    COMMAND ${CMAKE_COMMAND} -E copy ${plugin_license} ${stage}/LICENSE.md
    COMMAND ${CMAKE_COMMAND} -E copy ${decoder_license} ${stage}/DECODER-LICENSE.md
    COMMAND ${CMAKE_COMMAND} -E chdir ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>
            ${CMAKE_COMMAND} -E tar cf ${zip} --format=zip -- VGS
    DEPENDS vgs_3dsmax ${CMAKE_CURRENT_SOURCE_DIR}/package/PackageContents.xml.in
            ${plugin_license} ${decoder_license}
    COMMENT "Packaging the 3ds Max plugin ${VGS_3DSMAX_VERSION} for 3ds Max ${max_year}"
    VERBATIM)
add_dependencies(vgs_3dsmax_package vgs_3dsmax)
# For the plugins installer (cmake/VGSInstallers.cmake): the package folder, and the Max it
# is for, by year and by its registry key (3ds Max 2027 is 29.0).
math(EXPR max_registry "${max_year} - 1998")
set_target_properties(vgs_3dsmax_package PROPERTIES
    VGS_PACKAGE_DIR "${stage}" VGS_HOST_VERSION "${max_year}" VGS_HOST_REGISTRY "${max_registry}.0")

#   cmake --install build_win64 --config Release --component 3dsmax --prefix D:/ship
install(FILES ${zip} DESTINATION 3dsmax COMPONENT 3dsmax)
