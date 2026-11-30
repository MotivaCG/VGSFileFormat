# Installers for the Qt applications built from the top level (VGS_BUILD_INSTALLERS): target
# `installers`, or <App>_installer for one, outside ALL so that a build does not redeploy. For
# each, its deploy.ps1 fills <its build folder>/deploy (the program, Qt, the MSVC runtime and
# whatever else that application carries) and Inno Setup 6 packs that folder with the
# application's installer/*.iss into installers/<App>Installer_<version>.exe, the version read
# from the application's own header as always.
#
# windeployqt copies the MSVC runtime only when it finds Visual C++ in the environment, which a
# shell outside the Developer Command Prompt does not have: without it the installer comes out
# smaller and fails on a clean PC. VCINSTALLDIR and VCToolsRedistDir are therefore given to the
# deploy step from the compiler CMake is using.

find_program(VGS_ISCC ISCC HINTS "C:/Program Files (x86)/Inno Setup 6" "C:/Program Files/Inno Setup 6"
             DOC "Inno Setup 6's compiler, ISCC.exe")
if(NOT VGS_ISCC)
  message(FATAL_ERROR "VGS_BUILD_INSTALLERS needs Inno Setup 6 (ISCC.exe): install it or set VGS_ISCC")
endif()

string(REGEX MATCH "^(.*/VC)/Tools/MSVC/" vgs_vc_match "${CMAKE_CXX_COMPILER}")
set(vgs_vc_dir "${CMAKE_MATCH_1}")
file(GLOB vgs_redist_dirs LIST_DIRECTORIES true "${vgs_vc_dir}/Redist/MSVC/14.*")
list(FILTER vgs_redist_dirs INCLUDE REGEX "/14\\.[0-9.]+$")
list(SORT vgs_redist_dirs COMPARE NATURAL ORDER DESCENDING)
list(GET vgs_redist_dirs 0 vgs_redist_dir)
if(NOT vgs_vc_dir OR NOT EXISTS "${vgs_redist_dir}")
  message(FATAL_ERROR "VGS_BUILD_INSTALLERS: no MSVC redistributable found beside ${CMAKE_CXX_COMPILER}")
endif()
file(TO_NATIVE_PATH "${vgs_vc_dir}/" vgs_vc_native)
file(TO_NATIVE_PATH "${vgs_redist_dir}/" vgs_redist_native)
get_filename_component(vgs_qt_bin "${Qt6_DIR}/../../../bin" ABSOLUTE)
file(TO_NATIVE_PATH "${vgs_qt_bin}" vgs_qt_bin_native)

# vgs_installer(<target> <application source folder> <.iss inside it>)
function(vgs_installer target source iss)
  get_target_property(build_dir ${target} BINARY_DIR)
  file(TO_NATIVE_PATH "${build_dir}" build_native)
  add_custom_target(${target}_installer
      COMMAND ${CMAKE_COMMAND} -E env "VCINSTALLDIR=${vgs_vc_native}" "VCToolsRedistDir=${vgs_redist_native}"
              powershell -NoProfile -ExecutionPolicy Bypass -File "${source}/deploy.ps1"
              -BuildDir "${build_native}" -Configuration $<CONFIG> -QtBin "${vgs_qt_bin_native}"
      COMMAND "${VGS_ISCC}" /Q "/DMyAppPathToInclude=${build_native}\\deploy" "${source}/${iss}"
      COMMENT "Deploying ${target} and compiling its installer into ${CMAKE_SOURCE_DIR}/installers"
      VERBATIM)
  add_dependencies(${target}_installer ${target})
  add_dependencies(installers ${target}_installer)
endfunction()

add_custom_target(installers)

if(TARGET VGSEditor)
  vgs_installer(VGSEditor "${CMAKE_SOURCE_DIR}/editor" installer/VGSEditor_InnoSetup.iss)
endif()
if(TARGET PGSEditor)
  vgs_installer(PGSEditor "${CMAKE_SOURCE_DIR}/pgseditor" installer/PGSEditor_InnoSetup.iss)
endif()
if(TARGET VGSViewer)
  vgs_installer(VGSViewer "${CMAKE_SOURCE_DIR}/viewer" installer/VGSViewer_InnoSetup.iss)
endif()

# The plugins installer: the 3ds Max, Houdini and Unreal plugins built here, staged into one
# folder by plugins/installer/stage_plugins.cmake and packed by VGSPlugins_InnoSetup.iss into
# installers/VGSPluginsInstaller_v<version>.exe. The Unreal components (one per engine in
# VGS_UNREAL_ENGINES) are written into an include beside the build.
# The plugins carry the version of the applications they ship with, VGS Editor's.
file(STRINGS "${CMAKE_SOURCE_DIR}/editor/licensemanagement.h" vgs_editor_version
     REGEX "^#define[ \t]+VERSION_NAME[ \t]+\"v[0-9.]+\"")
string(REGEX MATCH "[0-9]+[.][0-9]+[.][0-9]+" vgs_plugins_version "${vgs_editor_version}")
if(NOT vgs_plugins_version)
  message(FATAL_ERROR "VERSION_NAME not found in editor/licensemanagement.h")
endif()
set(vgs_plugin_targets)
set(vgs_plugin_stage_args)
set(vgs_plugin_iscc_args)
if(TARGET vgs_3dsmax_package)
  get_target_property(dir vgs_3dsmax_package VGS_PACKAGE_DIR)
  get_target_property(year vgs_3dsmax_package VGS_HOST_VERSION)
  get_target_property(key vgs_3dsmax_package VGS_HOST_REGISTRY)
  list(APPEND vgs_plugin_targets vgs_3dsmax_package)
  list(APPEND vgs_plugin_stage_args "-DMAX_DIR=${dir}")
  list(APPEND vgs_plugin_iscc_args "/DMaxYear=${year}" "/DMaxRegistry=${key}")
endif()
if(TARGET vgs_houdini_package)
  get_target_property(dir vgs_houdini_package VGS_PACKAGE_DIR)
  get_target_property(version vgs_houdini_package VGS_HOST_VERSION)
  list(APPEND vgs_plugin_targets vgs_houdini_package)
  list(APPEND vgs_plugin_stage_args "-DHOUDINI_DIR=${dir}")
  list(APPEND vgs_plugin_iscc_args "/DHoudiniVersion=${version}")
endif()
# The Blender add-on is not in the installer (Blender installs its own zip), but goes beside it.
set(vgs_plugin_extra_commands)
if(TARGET vgs_blender_addon)
  get_target_property(zip vgs_blender_addon VGS_PACKAGE_FILE)
  list(APPEND vgs_plugin_extra_commands
       COMMAND ${CMAKE_COMMAND} -E copy_if_different "${zip}" "${CMAKE_SOURCE_DIR}/installers/")
endif()
set(parts "")
set(engines_shown)
set(engines_found)
if(TARGET unreal_packages)
  get_target_property(dir unreal_packages VGS_PACKAGE_DIR)
  string(REPLACE ";" "," engine_arg "${VGS_UNREAL_ENGINES}")
  list(APPEND vgs_plugin_targets unreal_packages)
  list(APPEND vgs_plugin_stage_args "-DUNREAL_DIR=${dir}" "-DENGINES=${engine_arg}")
  # Per engine: a component with VGS and PGS under it, their files and their clean-up.
  set(component_lines [=[
Name: "@id@"; Description: "Unreal Engine @engine@"; Types: found custom; Check: HasUnreal('@engine@')
Name: "@id@\vgs"; Description: "VGS: 4D captures"; Types: found custom; Check: HasUnreal('@engine@')
Name: "@id@\pgs"; Description: "PGS: static captures"; Types: found custom; Check: HasUnreal('@engine@')
]=])
  set(file_lines [=[
Source: "{#Stage}\unreal\UE@engine@\VGS\*"; DestDir: "{code:UnrealPlugins|@engine@}\VGS"; Components: @id@\vgs; Flags: ignoreversion recursesubdirs createallsubdirs
Source: "{#Stage}\unreal\UE@engine@\PGS\*"; DestDir: "{code:UnrealPlugins|@engine@}\PGS"; Components: @id@\pgs; Flags: ignoreversion recursesubdirs createallsubdirs
]=])
  set(delete_lines [=[
Type: filesandordirs; Name: "{code:UnrealPlugins|@engine@}\VGS"; Components: @id@\vgs
Type: filesandordirs; Name: "{code:UnrealPlugins|@engine@}\PGS"; Components: @id@\pgs
]=])
  set(components "[Components]\n")
  set(files "[Files]\n")
  set(deletes "[InstallDelete]\n")
  foreach(engine IN LISTS VGS_UNREAL_ENGINES)
    string(REPLACE "." "" id "ue${engine}")
    string(CONFIGURE "${component_lines}" lines @ONLY)
    string(APPEND components "${lines}")
    string(CONFIGURE "${file_lines}" lines @ONLY)
    string(APPEND files "${lines}")
    string(CONFIGURE "${delete_lines}" lines @ONLY)
    string(APPEND deletes "${lines}")
    list(APPEND engines_shown "${engine}")
    list(APPEND engines_found "HasUnreal('${engine}')")
  endforeach()
  set(parts "${components}\n${files}\n${deletes}")
endif()
list(JOIN engines_shown ", " engines_shown)
list(JOIN engines_found " or " engines_found)
if(NOT engines_found)
  set(engines_found "False")
endif()
if(vgs_plugin_targets)
  set(parts_file "${CMAKE_BINARY_DIR}/installer/VGSPlugins_parts.iss")
  set(parts_head [=[
; Generated by cmake/VGSInstallers.cmake: the Unreal engines the plugins were packaged for.
#define UnrealEngines "@engines_shown@"
#define UnrealFound "@engines_found@"

]=])
  string(CONFIGURE "${parts_head}" head @ONLY)
  file(CONFIGURE OUTPUT "${parts_file}" CONTENT "${head}${parts}" @ONLY)
  set(stage "${CMAKE_BINARY_DIR}/installer/$<CONFIG>/plugins")
  file(TO_NATIVE_PATH "${stage}" stage_native)
  file(TO_NATIVE_PATH "${parts_file}" parts_native)
  add_custom_target(VGSPlugins_installer
      COMMAND ${CMAKE_COMMAND} "-DSTAGE=${stage}" ${vgs_plugin_stage_args}
              -P "${CMAKE_SOURCE_DIR}/plugins/installer/stage_plugins.cmake"
      COMMAND "${VGS_ISCC}" /Q "/DStage=${stage_native}" "/DParts=${parts_native}"
              "/DMyAppVersion=${vgs_plugins_version}" ${vgs_plugin_iscc_args}
              "${CMAKE_SOURCE_DIR}/plugins/installer/VGSPlugins_InnoSetup.iss"
      ${vgs_plugin_extra_commands}
      COMMENT "Staging the plugins and compiling their installer into ${CMAKE_SOURCE_DIR}/installers"
      VERBATIM)
  add_dependencies(VGSPlugins_installer ${vgs_plugin_targets})
  if(TARGET vgs_blender_addon)
    add_dependencies(VGSPlugins_installer vgs_blender_addon)
  endif()
  add_dependencies(installers VGSPlugins_installer)
endif()
