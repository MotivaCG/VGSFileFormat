# The Blender add-on, packaged as the .zip Blender installs: Edit > Preferences > Get
# Extensions > Install from Disk.
#
#   <build>/plugins/blender/<config>/vgs/                  the add-on, unpacked
#   <build>/plugins/blender/<config>/vgs-blender-<version>.zip  the same, to install
#
# The unpacked folder is there for development: point Blender at it (a junction into the
# user extensions directory does it) and a rebuild is picked up on restart.
#
# The version is the plugins' (cmake/VGSPluginsVersion.cmake), written into the manifest the
# zip carries; the one in the source manifest is not used.

set(addon vgs)
set(addon_dir ${CMAKE_CURRENT_SOURCE_DIR}/${addon})

set(addon_version ${VGS_PLUGINS_VERSION})
set(manifest ${CMAKE_CURRENT_BINARY_DIR}/blender_manifest.toml)
vgs_versioned_copy(${addon_dir}/blender_manifest.toml ${manifest}
    "\nversion *= *\"[^\"]*\"" "\nversion = \"${addon_version}\"")

set(addon_files
    blender_manifest.toml
    LICENSE.md
    LICENSE.txt
    __init__.py
    native.py
    playback.py
    properties.py
    operators.py
    scatter.py
    shading.py
    interface.py
    logo.png)
set(addon_sources "")
foreach(file ${addon_files})
  if(NOT file STREQUAL "blender_manifest.toml")
    list(APPEND addon_sources ${addon_dir}/${file})
  endif()
endforeach()

set(stage ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/${addon})
set(zip ${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/vgs-blender-${addon_version}.zip)
set(decoder_license ${CMAKE_SOURCE_DIR}/decoder/LICENSE.md)

# The manifest sits at the root of the zip, not in a folder, which is what Blender expects
# of an extension package.
add_custom_target(vgs_blender_addon ALL
    COMMAND ${CMAKE_COMMAND} -E remove_directory ${stage}
    COMMAND ${CMAKE_COMMAND} -E make_directory ${stage}/bin
    COMMAND ${CMAKE_COMMAND} -E copy ${addon_sources} ${stage}
    COMMAND ${CMAKE_COMMAND} -E copy ${manifest} ${stage}
    COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_FILE:vgsbridge> ${stage}/bin
    COMMAND ${CMAKE_COMMAND} -E copy ${decoder_license} ${stage}/bin/LICENSE.md
    COMMAND ${CMAKE_COMMAND} -E chdir ${stage}
            ${CMAKE_COMMAND} -E tar cf ${zip} --format=zip --
            ${addon_files} bin/$<TARGET_FILE_NAME:vgsbridge> bin/LICENSE.md
    DEPENDS vgsbridge ${addon_sources} ${manifest} ${decoder_license}
    COMMENT "Packaging the Blender add-on ${addon} ${addon_version}"
    VERBATIM)
add_dependencies(vgs_blender_addon vgsbridge)
# For the plugins installer target, which copies the zip beside the installer it builds.
set_target_properties(vgs_blender_addon PROPERTIES VGS_PACKAGE_FILE ${zip})

# Beside INSTALL/decoder and INSTALL/encoder, as its own component:
#
#   cmake --install build_win64 --config Release --component blender --prefix D:/ship
install(FILES ${zip} ${CMAKE_CURRENT_SOURCE_DIR}/INSTALL.txt DESTINATION blender COMPONENT blender)
