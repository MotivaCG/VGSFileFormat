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
