# The test suite.
#
# Two kinds. The ones that need a capture to work on are skipped unless one is supplied,
# because a repository cannot carry a 300 MB fixture:
#
#   cmake -S . -B build_win64 -DVGS_TEST_MINT=D:/captures/boxing.mint
#   ctest --test-dir build_win64 -C Release --output-on-failure
#
# The ones that do not need a fixture always run, and the most important of them is one of
# those: keyleak reads the built artefacts and fails if the signing key is inside anything
# the decoder ships. That check has to run on every build, not only on the machines that
# happen to have a capture lying about.

set(VGS_TEST_MINT "" CACHE FILEPATH "A .mint capture for the tests that need one")

# ---- always ----------------------------------------------------------------------------

add_executable(vgs_hybrid hybrid.cpp)
target_include_directories(vgs_hybrid PRIVATE ${VGS_CORE_INCLUDE_DIRS})
target_link_libraries(vgs_hybrid PRIVATE ${VGS_DECODER_LINK})
vgs_apply_settings(vgs_hybrid)
add_test(NAME hybrid_codecs COMMAND vgs_hybrid)

# Lossy (encoding 3): built always, run on the capture below when there is one, or by hand
# on any .vgs or .mint: vgs_lossy <source> <output.vgs>.
add_executable(vgs_lossy lossy.cpp)
target_include_directories(vgs_lossy PRIVATE ${VGS_CORE_INCLUDE_DIRS})
target_link_libraries(vgs_lossy PRIVATE ${VGS_ENCODER_LINK} ${VGS_DECODER_LINK})
vgs_apply_settings(vgs_lossy)
if(EXISTS "${VGS_TEST_CAPTURE}")
  add_test(NAME lossy_capture COMMAND vgs_lossy ${VGS_TEST_CAPTURE} ${CMAKE_CURRENT_BINARY_DIR}/lossy_capture.vgs)
  set_tests_properties(lossy_capture PROPERTIES FIXTURES_SETUP lossy)
endif()

add_executable(vgs_framepack framepack.cpp)
target_link_libraries(vgs_framepack PRIVATE ${VGS_DECODER_LINK})
vgs_apply_settings(vgs_framepack)
add_test(NAME plugin_framepack COMMAND vgs_framepack)

# The Unreal plugin's splat buffers, read back through a transcription of Epic's renderer.
# The plugin needs Unreal to build; its layouts do not. Given a .vgs it also packs real
# frames through vgsbridge and times them: vgs_unreal_layout D:/captures/boxing.vgs
add_executable(vgs_unreal_layout unreal_layout.cpp)
target_include_directories(vgs_unreal_layout PRIVATE
    ${CMAKE_SOURCE_DIR}/plugins/unreal/VGS/Source/VGSRuntime/Private)
vgs_apply_settings(vgs_unreal_layout)
if(TARGET vgsbridge)
  target_compile_definitions(vgs_unreal_layout PRIVATE VGS_UNREAL_LAYOUT_WITH_BRIDGE)
  target_link_libraries(vgs_unreal_layout PRIVATE vgsbridge)
  add_custom_command(TARGET vgs_unreal_layout POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              $<TARGET_FILE:vgsbridge> $<TARGET_FILE_DIR:vgs_unreal_layout>)
endif()
add_test(NAME plugin_unreal_layout COMMAND vgs_unreal_layout)

# The PGS plugin's import without Unreal: reading Gaussian splat PLYs, the records,
# clusters and normal words its asset keeps, and the normals estimate for PLYs without them.
# Given a .ply it also reads, builds and estimates that one: vgs_unreal_static some.ply
add_executable(vgs_unreal_static unreal_static.cpp
    ${CMAKE_SOURCE_DIR}/editor/gaussiannormals.cpp ${CMAKE_SOURCE_DIR}/editor/normalrigs.cpp)
target_include_directories(vgs_unreal_static PRIVATE
    ${CMAKE_SOURCE_DIR}/plugins/unreal/VGS/Source/VGSRuntime/Private
    ${CMAKE_SOURCE_DIR}/plugins/unreal/PGS/Source/PGSRuntime/Public
    ${CMAKE_SOURCE_DIR}/plugins/unreal/PGS/Source/PGSEditor/Private
    ${CMAKE_SOURCE_DIR}/editor
    ${CMAKE_SOURCE_DIR}/editor/dependencies/eigen)
vgs_apply_settings(vgs_unreal_static)
add_test(NAME plugin_unreal_static COMMAND vgs_unreal_static)

# The plugin's packed playback: vgsbridge's packed chunks evaluated by a C++ twin of the
# plugin's compute shader, against the frames vgsbridge evaluates itself. It needs a
# capture, so ctest runs it only when VGS_TEST_CAPTURE names one.
if(TARGET vgsbridge)
  add_executable(vgs_unreal_packed unreal_packed.cpp unreal_packed_reference.h)
  vgs_apply_settings(vgs_unreal_packed)
  target_link_libraries(vgs_unreal_packed PRIVATE vgsbridge)
  add_custom_command(TARGET vgs_unreal_packed POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
              $<TARGET_FILE:vgsbridge> $<TARGET_FILE_DIR:vgs_unreal_packed>)
  set(VGS_TEST_CAPTURE "" CACHE FILEPATH "A .vgs capture for the tests that need a real one")
  if(VGS_TEST_CAPTURE AND EXISTS "${VGS_TEST_CAPTURE}")
    add_test(NAME plugin_unreal_packed COMMAND vgs_unreal_packed "${VGS_TEST_CAPTURE}")
    # The same capture saved lossy (lossy_capture writes it): the tracks shader's twin.
    add_test(NAME plugin_unreal_packed_lossy COMMAND vgs_unreal_packed ${CMAKE_CURRENT_BINARY_DIR}/lossy_capture.vgs)
    set_tests_properties(plugin_unreal_packed_lossy PROPERTIES FIXTURES_REQUIRED lossy)
  endif()
endif()

add_executable(vgs_entropy entropy.cpp)
target_include_directories(vgs_entropy PRIVATE ${VGS_CORE_INCLUDE_DIRS})
target_link_libraries(vgs_entropy PRIVATE ${VGS_DECODER_LINK})
vgs_apply_settings(vgs_entropy)
add_test(NAME entropy_search COMMAND vgs_entropy)

# Clusters on any capture written since they were added: vgs_clusters <capture.vgs>.
add_executable(vgs_clusters clusters.cpp)
target_link_libraries(vgs_clusters PRIVATE ${VGS_DECODER_LINK})
vgs_apply_settings(vgs_clusters)
if(EXISTS "${VGS_TEST_CAPTURE}")
  add_test(NAME clusters_lossy_capture COMMAND vgs_clusters ${CMAKE_CURRENT_BINARY_DIR}/lossy_capture.vgs 3)
  set_tests_properties(clusters_lossy_capture PROPERTIES FIXTURES_REQUIRED lossy)
endif()

add_executable(vgs_motion motion.cpp)
target_include_directories(vgs_motion PRIVATE ${VGS_CORE_INCLUDE_DIRS})
target_link_libraries(vgs_motion PRIVATE ${VGS_DECODER_LINK})
vgs_apply_settings(vgs_motion)
add_test(NAME motion_arithmetic COMMAND vgs_motion)

add_executable(vgs_keyleak keyleak.cpp)
target_include_directories(vgs_keyleak PRIVATE ${VGS_CORE_INCLUDE_DIRS})
vgs_apply_settings(vgs_keyleak)

# The decoder must not contain the key; the encoder must, or the test is looking for the
# wrong bytes and proves nothing. Generator expressions because the path of a built
# artefact is only known at build time on a multi-config generator.
add_test(NAME keyleak_decoder
         COMMAND vgs_keyleak --absent
                 $<TARGET_FILE:vgsdecoder>
                 $<TARGET_FILE:vgsinfo>
                 $<TARGET_FILE:vgsplay>
                 $<TARGET_FILE:vgspagecost>)
add_test(NAME keyleak_encoder
         COMMAND vgs_keyleak --present
                 $<TARGET_FILE:vgsencoder>
                 $<TARGET_FILE:vgsencode>)
# vgsbridge, the library integrations load, compiles the decoder's sources itself rather
# than linking the decoder, so it is its own artefact and needs its own check.
if(TARGET vgsbridge)
  add_test(NAME keyleak_bridge
           COMMAND vgs_keyleak --absent $<TARGET_FILE:vgsbridge>)
endif()
# So does the Houdini plugin, built when a Houdini installation was found.
if(TARGET vgs_houdini)
  add_test(NAME keyleak_houdini
           COMMAND vgs_keyleak --absent $<TARGET_FILE:vgs_houdini>)
endif()
# And the 3ds Max plugin, built when a 3ds Max SDK was found.
if(TARGET vgs_3dsmax)
  add_test(NAME keyleak_3dsmax
           COMMAND vgs_keyleak --absent $<TARGET_FILE:vgs_3dsmax>)
endif()

# ---- with a capture ---------------------------------------------------------------------

if(VGS_TEST_MINT STREQUAL "")
  message(STATUS "VGS_TEST_MINT is not set: the tests that need a capture will be skipped")
  return()
endif()

if(NOT EXISTS "${VGS_TEST_MINT}")
  message(FATAL_ERROR "VGS_TEST_MINT is set to ${VGS_TEST_MINT}, which does not exist")
endif()

set(fixture ${CMAKE_CURRENT_BINARY_DIR}/roundtrip.vgs)

add_executable(vgs_roundtrip roundtrip.cpp)
target_include_directories(vgs_roundtrip PRIVATE ${VGS_CORE_INCLUDE_DIRS})
target_link_libraries(vgs_roundtrip PRIVATE ${VGS_ENCODER_LINK} ${VGS_DECODER_LINK})
vgs_apply_settings(vgs_roundtrip)

add_executable(vgs_tamper tampertest.cpp)
target_link_libraries(vgs_tamper PRIVATE ${VGS_DECODER_LINK})
vgs_apply_settings(vgs_tamper)

# roundtrip writes the capture the others read, so it goes first and they wait for it.
add_test(NAME roundtrip COMMAND vgs_roundtrip ${VGS_TEST_MINT} ${fixture})
set_tests_properties(roundtrip PROPERTIES FIXTURES_SETUP capture)

# Every supported SH degree is written into the VGS header and reconstructed by
# the decoder. SH2's unused slot is checked by the default roundtrip above.
foreach(sh_degree 0 1 3)
  add_test(NAME roundtrip_sh${sh_degree}
           COMMAND vgs_roundtrip ${VGS_TEST_MINT}
                   ${CMAKE_CURRENT_BINARY_DIR}/roundtrip_sh${sh_degree}.vgs
                   --sh=${sh_degree})
endforeach()

set(search_fixture ${CMAKE_CURRENT_BINARY_DIR}/roundtrip_search.vgs)
add_test(NAME roundtrip_entropy_search
         COMMAND vgs_roundtrip ${VGS_TEST_MINT} ${search_fixture} --entropy-search)
set_tests_properties(roundtrip_entropy_search PROPERTIES FIXTURES_SETUP capture_search)
add_test(NAME tamper_entropy_search COMMAND vgs_tamper ${search_fixture})
add_test(NAME tool_play_entropy_search COMMAND vgsplay ${search_fixture})
set_tests_properties(tamper_entropy_search tool_play_entropy_search PROPERTIES FIXTURES_REQUIRED capture_search)

set(split_fixture ${CMAKE_CURRENT_BINARY_DIR}/roundtrip_split_sh.vgs)
add_test(NAME roundtrip_temporal_sh_split
         COMMAND vgs_roundtrip ${VGS_TEST_MINT} ${split_fixture} --split-temporal-sh)
set_tests_properties(roundtrip_temporal_sh_split PROPERTIES FIXTURES_SETUP capture_split)
add_test(NAME tamper_temporal_sh_split COMMAND vgs_tamper ${split_fixture})
add_test(NAME tool_play_temporal_sh_split COMMAND vgsplay ${split_fixture})
set_tests_properties(tamper_temporal_sh_split tool_play_temporal_sh_split PROPERTIES FIXTURES_REQUIRED capture_split)

add_executable(vgs_verify_source verify_source.cpp)
target_include_directories(vgs_verify_source PRIVATE ${VGS_CORE_INCLUDE_DIRS})
target_link_libraries(vgs_verify_source PRIVATE ${VGS_ENCODER_LINK})
vgs_apply_settings(vgs_verify_source)
add_test(NAME entropy_source_parity
         COMMAND vgs_verify_source ${VGS_TEST_MINT} ${fixture} ${search_fixture} ${split_fixture})
set_tests_properties(entropy_source_parity PROPERTIES FIXTURES_REQUIRED "capture;capture_search;capture_split")

add_test(NAME lossy COMMAND vgs_lossy ${VGS_TEST_MINT} ${CMAKE_CURRENT_BINARY_DIR}/lossy.vgs)

add_test(NAME tamper COMMAND vgs_tamper ${fixture})
set_tests_properties(tamper PROPERTIES FIXTURES_REQUIRED capture)
add_test(NAME clusters COMMAND vgs_clusters ${fixture})
set_tests_properties(clusters PROPERTIES FIXTURES_REQUIRED capture)

# The tools are part of the delivery, so they are run rather than only built: a sample
# that does not survive its own capture is not a sample anybody should copy from.
add_test(NAME tool_info COMMAND vgsinfo ${fixture})
# vgsplay exercises both delivery modes in one run, which is why it is worth running as
# a test: the packed path is not touched by anything else in this suite.
add_test(NAME tool_play COMMAND vgsplay ${fixture})
add_test(NAME tool_dump COMMAND vgsdump ${fixture} 0.5 ${CMAKE_CURRENT_BINARY_DIR}/frame.ply)
# vgspagecost walks every chunk at every detail level, which makes it the one run in
# this suite that goes through Detail::Positions via prepare() on a whole capture.
add_test(NAME tool_pagecost COMMAND vgspagecost ${fixture} --rounds 1)
set_tests_properties(tool_info tool_play tool_dump tool_pagecost PROPERTIES FIXTURES_REQUIRED capture)

# The same source uncompressed is still a .vgs, read by the same code: the header, not
# the extension, says its pages are stored as they are.
add_test(NAME uncompressed_encode
         COMMAND vgsencode ${VGS_TEST_MINT} ${CMAKE_CURRENT_BINARY_DIR}/roundtrip_uncompressed.vgs
                 --uncompressed --quiet)
add_test(NAME uncompressed_info COMMAND vgsinfo ${CMAKE_CURRENT_BINARY_DIR}/roundtrip_uncompressed.vgs)
set_tests_properties(uncompressed_encode PROPERTIES FIXTURES_SETUP uncompressed)
set_tests_properties(uncompressed_info PROPERTIES FIXTURES_REQUIRED uncompressed
                     PASS_REGULAR_EXPRESSION "uncompressed pages")

# The web read-ahead's byte bookkeeping, which decides whether a capture is downloaded
# once or twice and is the kind of thing only a test can keep honest. It needs no
# capture, no WebAssembly and no browser, so it runs wherever node does and is simply
# skipped where it does not.
find_program(VGS_NODE NAMES node node.exe)
if(VGS_NODE)
  add_test(NAME web_readahead
           COMMAND ${VGS_NODE} ${CMAKE_CURRENT_SOURCE_DIR}/spans.mjs)
endif()
