# Stages every plugin built into one folder for VGSPlugins_InnoSetup.iss (cmake -P):
#   STAGE         the folder to fill, emptied first
#   MAX_DIR       the 3ds Max package folder (VGS), optional
#   HOUDINI_DIR   the Houdini package folder (vgs.json and vgs/), optional
#   UNREAL_DIR    the Unreal packages folder (UE<engine>/<plugin>-unreal-*-Win64.zip), optional
#   ENGINES       the engines to take from it, separated by commas
#   VERSION       the plugins' version: older packages left in the folder are not taken
# giving STAGE/3dsmax/VGS, STAGE/houdini/{vgs.json,vgs} and STAGE/unreal/UE<engine>/{VGS,PGS}.

file(REMOVE_RECURSE "${STAGE}")
file(MAKE_DIRECTORY "${STAGE}")

if(MAX_DIR)
  if(NOT EXISTS "${MAX_DIR}/PackageContents.xml")
    message(FATAL_ERROR "No 3ds Max package in ${MAX_DIR}")
  endif()
  file(COPY "${MAX_DIR}" DESTINATION "${STAGE}/3dsmax")
endif()

if(HOUDINI_DIR)
  if(NOT EXISTS "${HOUDINI_DIR}/vgs.json")
    message(FATAL_ERROR "No Houdini package in ${HOUDINI_DIR}")
  endif()
  file(COPY "${HOUDINI_DIR}/vgs.json" "${HOUDINI_DIR}/vgs" DESTINATION "${STAGE}/houdini")
endif()

if(UNREAL_DIR)
  string(REPLACE "," ";" engines "${ENGINES}")
  foreach(engine IN LISTS engines)
    file(GLOB zips "${UNREAL_DIR}/UE${engine}/*-unreal-${VERSION}-UE${engine}-Win64.zip")
    list(LENGTH zips count)
    if(NOT count EQUAL 2)
      message(FATAL_ERROR "Expected the VGS and PGS ${VERSION} packages in ${UNREAL_DIR}/UE${engine}, found ${count}")
    endif()
    foreach(zip IN LISTS zips)
      file(ARCHIVE_EXTRACT INPUT "${zip}" DESTINATION "${STAGE}/unreal/UE${engine}")
    endforeach()
    foreach(plugin VGS PGS)
      if(NOT EXISTS "${STAGE}/unreal/UE${engine}/${plugin}/${plugin}.uplugin")
        message(FATAL_ERROR "The UE ${engine} packages hold no ${plugin}/${plugin}.uplugin")
      endif()
    endforeach()
  endforeach()
endif()
