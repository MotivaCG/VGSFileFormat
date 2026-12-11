# The Unreal Engine plugin, assembled into the folder a project's Plugins directory takes:
#
#   <build>/plugins/unreal/<config>/VGS/                  the plugin, ready to copy or link
#   <build>/plugins/unreal/<config>/vgs-unreal-<version>.zip  the same, to unzip into Plugins/
#
# CMake does not build the plugin - Unreal does, when the project that holds it is built.
# What this step adds to the sources is what they need from the rest of the tree: the
# bridge's header to compile against, and vgsbridge.dll with its licence to load at run
# time. VGSRuntime.Build.cs looks for both inside the plugin, so the plugin is used from
# here and not from plugins/unreal/VGS directly.
#
# Only the plugin's own files go in the zip; whatever Unreal builds into the folder
# (Binaries/Win64, Intermediate) stays out of it. The staged Source/ is replaced on every
# build, and so is Shaders/, so a file removed from the tree does not linger there.
#
# Resources/InverseToneCurve holds the data of Epic's inverse tone curve LUTs, which the
# renderer copy builds its textures from (EPIC_RENDERER_COPY.md); the icon is added beside it.
#
# Content/ holds the editor's assets (the actor's icon, the shadow light function), saved by
# Unreal 5.9 for development; the precompiled packages remake them with each engine. A running editor keeps vgsbridge.dll open, so it is only replaced when it changed.
#
# The version is the plugins' (cmake/VGSPluginsVersion.cmake), written into the staged
# .uplugin as its VersionName; the one in the source .uplugin is not used.

set(plugin VGS)
set(plugin_dir ${CMAKE_CURRENT_SOURCE_DIR}/${plugin})

set(plugin_version ${VGS_PLUGINS_VERSION})
set(uplugin ${CMAKE_CURRENT_BINARY_DIR}/VGS.uplugin)
vgs_versioned_copy(${plugin_dir}/VGS.uplugin ${uplugin}
    "\"VersionName\" *: *\"[^\"]*\"" "\"VersionName\": \"${plugin_version}\"")

file(GLOB_RECURSE plugin_sources CONFIGURE_DEPENDS ${plugin_dir}/Source/* ${plugin_dir}/Shaders/* ${plugin_dir}/Content/* ${plugin_dir}/Resources/*)

set(out ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>)
set(stage ${out}/${plugin})
set(zip ${out}/vgs-unreal-${plugin_version}.zip)
set(bridge_header ${CMAKE_SOURCE_DIR}/plugins/vgsbridge/include/vgsbridge.h)
set(decoder_license ${CMAKE_SOURCE_DIR}/decoder/LICENSE.md)
set(icon ${CMAKE_CURRENT_SOURCE_DIR}/Icon128.png) # logo.png at the 128 px Unreal asks for
set(third_party_bin ${stage}/Binaries/ThirdParty/vgsbridge/Win64)

add_custom_target(vgs_unreal_plugin ALL
    COMMAND ${CMAKE_COMMAND} -E remove_directory ${stage}/Source
    COMMAND ${CMAKE_COMMAND} -E remove_directory ${stage}/Shaders
    COMMAND ${CMAKE_COMMAND} -E make_directory ${stage}/Source/ThirdParty/vgsbridge/include
    COMMAND ${CMAKE_COMMAND} -E make_directory ${third_party_bin}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${stage}/Resources
    COMMAND ${CMAKE_COMMAND} -E copy ${uplugin} ${stage}
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${plugin_dir}/Source ${stage}/Source
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${plugin_dir}/Shaders ${stage}/Shaders
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${plugin_dir}/Content ${stage}/Content
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${plugin_dir}/Resources ${stage}/Resources
    COMMAND ${CMAKE_COMMAND} -E copy ${bridge_header} ${stage}/Source/ThirdParty/vgsbridge/include
    COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:vgsbridge> ${third_party_bin}
    COMMAND ${CMAKE_COMMAND} -E copy ${decoder_license} ${third_party_bin}/LICENSE.md
    COMMAND ${CMAKE_COMMAND} -E copy ${icon} ${stage}/Resources/Icon128.png
    COMMAND ${CMAKE_COMMAND} -E chdir ${out}
            ${CMAKE_COMMAND} -E tar cf ${zip} --format=zip --
            ${plugin}/VGS.uplugin ${plugin}/Source ${plugin}/Shaders ${plugin}/Content ${plugin}/Resources ${plugin}/Binaries/ThirdParty
    DEPENDS vgsbridge ${uplugin} ${plugin_sources} ${bridge_header} ${decoder_license} ${icon}
    COMMENT "Assembling the Unreal plugin ${plugin} ${plugin_version}"
    VERBATIM)
add_dependencies(vgs_unreal_plugin vgsbridge)

#   cmake --install build_win64 --config Release --component unreal --prefix D:/ship
install(FILES ${zip} DESTINATION unreal COMPONENT unreal)

# ---- PGS: static Gaussian splat characters from PLY files ---------------------------
#
#   <build>/plugins/unreal/<config>/PGS/                    the plugin
#   <build>/plugins/unreal/<config>/pgs-unreal-<version>.zip
#
# Shares the renderer copy, its shaders and LUTs, and the float layout with the VGS plugin,
# copied from plugins/unreal/VGS and renamed (tools/assemble_pgs.cmake), so the two can
# be enabled in one project; and the VGS editor's normals estimate, for PLYs without normals.
# PGS imports use the bundled vgsbridge decoder in the editor.

set(static_dir ${CMAKE_CURRENT_SOURCE_DIR}/PGS)
set(static_version ${VGS_PLUGINS_VERSION})
set(static_uplugin ${CMAKE_CURRENT_BINARY_DIR}/PGS.uplugin)
vgs_versioned_copy(${static_dir}/PGS.uplugin ${static_uplugin}
    "\"VersionName\" *: *\"[^\"]*\"" "\"VersionName\": \"${static_version}\"")
file(GLOB_RECURSE static_sources CONFIGURE_DEPENDS ${static_dir}/Source/*)
set(static_stage ${out}/PGS)
set(static_zip ${out}/pgs-unreal-${static_version}.zip)
set(editor_dir ${CMAKE_SOURCE_DIR}/editor)

add_custom_target(pgs_unreal_plugin ALL
    COMMAND ${CMAKE_COMMAND} -DVGS=${plugin_dir} -DSTATIC=${static_dir} -DEDITOR=${editor_dir} -DSTAGE=${static_stage}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/tools/assemble_pgs.cmake
    COMMAND ${CMAKE_COMMAND} -E copy ${static_uplugin} ${static_stage}
	COMMAND ${CMAKE_COMMAND} -E make_directory ${static_stage}/Source/ThirdParty/vgsbridge/include ${static_stage}/Binaries/ThirdParty/vgsbridge/Win64
	COMMAND ${CMAKE_COMMAND} -E copy ${bridge_header} ${static_stage}/Source/ThirdParty/vgsbridge/include
	COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:vgsbridge> ${static_stage}/Binaries/ThirdParty/vgsbridge/Win64
	COMMAND ${CMAKE_COMMAND} -E copy ${decoder_license} ${static_stage}/Binaries/ThirdParty/vgsbridge/Win64/LICENSE.md
    COMMAND ${CMAKE_COMMAND} -E copy ${icon} ${static_stage}/Resources/Icon128.png
    COMMAND ${CMAKE_COMMAND} -E chdir ${out}
            ${CMAKE_COMMAND} -E tar cf ${static_zip} --format=zip --
            PGS/PGS.uplugin PGS/Source PGS/Shaders PGS/Content PGS/Resources PGS/Binaries/ThirdParty
    DEPENDS ${static_dir}/PGS.uplugin ${static_uplugin} ${static_sources} ${plugin_sources}
            ${editor_dir}/gaussiannormals.h ${editor_dir}/gaussiannormals.cpp ${editor_dir}/normalrigs.cpp
            ${CMAKE_CURRENT_SOURCE_DIR}/tools/assemble_pgs.cmake ${icon}
    COMMENT "Assembling the Unreal plugin PGS ${static_version}"
    VERBATIM)

add_dependencies(pgs_unreal_plugin vgsbridge)

install(FILES ${static_zip} DESTINATION unreal COMPONENT unreal)

# ---- precompiled packages, one per engine ----------------------------------------------
#
#   -DVGS_UNREAL_ENGINES="5.8;5.9"
#
# builds both plugins with each engine's RunUAT (tools/package_plugins.ps1), makes their
# editor assets with that engine, checks that each package loads, and leaves the zips in
#   <build>/plugins/unreal/<config>/packages/UE<engine>/<plugin>-unreal-<version>-UE<engine>-Win64.zip
# Empty (the default) skips it: the assembled plugins above are source that any engine
# compiles when a project opens them. The packages are only rebuilt when the plugins'
# sources or the bridge change, one engine after another, since two RunUAT at once refuse
# to run.

set(VGS_UNREAL_ENGINES "" CACHE STRING
    "Unreal Engine versions to build precompiled plugin packages for, separated by ';' (e.g. 5.8;5.9; 5.8 is the oldest); empty for none")
set(VGS_UNREAL_ENGINE_ROOT "E:/UE_INSTALL" CACHE PATH
    "Folder holding the engines as UE_<major>.<minor>")
option(VGS_UNREAL_CHECK_PACKAGES "Open each package in a blank project to check it loads without rebuilding" ON)

if(VGS_UNREAL_ENGINES)
  set(package_zips)
  foreach(engine IN LISTS VGS_UNREAL_ENGINES)
    if(NOT EXISTS "${VGS_UNREAL_ENGINE_ROOT}/UE_${engine}/Engine/Build/BatchFiles/RunUAT.bat")
      message(FATAL_ERROR "VGS_UNREAL_ENGINES: no UE ${engine} with RunUAT under ${VGS_UNREAL_ENGINE_ROOT}")
    endif()
    list(APPEND package_zips
         ${out}/packages/UE${engine}/vgs-unreal-${plugin_version}-UE${engine}-Win64.zip
         ${out}/packages/UE${engine}/pgs-unreal-${static_version}-UE${engine}-Win64.zip)
  endforeach()
  string(REPLACE ";" "," engine_arg "${VGS_UNREAL_ENGINES}")
  set(check_arg)
  if(NOT VGS_UNREAL_CHECK_PACKAGES)
    set(check_arg -SkipCheck)
  endif()
  add_custom_command(OUTPUT ${package_zips}
      COMMAND powershell -NoProfile -ExecutionPolicy Bypass
              -File ${CMAKE_CURRENT_SOURCE_DIR}/tools/package_plugins.ps1
              -Engines ${engine_arg} -EngineRoot ${VGS_UNREAL_ENGINE_ROOT}
              -BuildDir ${CMAKE_BINARY_DIR} -Config $<CONFIG> -SkipAssemble ${check_arg}
      DEPENDS ${plugin_dir}/VGS.uplugin ${plugin_sources} ${static_dir}/PGS.uplugin ${static_sources}
              $<TARGET_FILE:vgsbridge> ${bridge_header}
              ${CMAKE_CURRENT_SOURCE_DIR}/tools/package_plugins.ps1 ${CMAKE_CURRENT_SOURCE_DIR}/tools/assemble_pgs.cmake
      COMMENT "Packaging the Unreal plugins for UE ${engine_arg}"
      VERBATIM)
  add_custom_target(unreal_packages ALL DEPENDS ${package_zips})
  add_dependencies(unreal_packages vgs_unreal_plugin pgs_unreal_plugin)
  # For the plugins installer (cmake/VGSInstallers.cmake): where the packages are.
  set_target_properties(unreal_packages PROPERTIES VGS_PACKAGE_DIR "${out}/packages")
  foreach(engine IN LISTS VGS_UNREAL_ENGINES)
    install(FILES ${out}/packages/UE${engine}/vgs-unreal-${plugin_version}-UE${engine}-Win64.zip
                  ${out}/packages/UE${engine}/pgs-unreal-${static_version}-UE${engine}-Win64.zip
            DESTINATION unreal/UE${engine} COMPONENT unreal)
  endforeach()
endif()
