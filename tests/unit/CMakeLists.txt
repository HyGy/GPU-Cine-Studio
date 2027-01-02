# Unit tests (configure with -DGCS_BUILD_TESTS=ON; run with ctest).
find_package(Qt6 REQUIRED COMPONENTS Test)

foreach(t tst_mcpcommon tst_mcpsession tst_schemacheck tst_timefmt tst_timelinecompact)
    add_executable(${t} ${t}.cpp)
    target_link_libraries(${t} PRIVATE gcs_mcp_common Qt6::Test)
    # tst_schemacheck reads src/core/ai/schemas/*.json from the source tree.
    target_compile_definitions(${t} PRIVATE GCS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    add_test(NAME ${t} COMMAND ${t})
endforeach()

# UndoStack is compiled straight from the app sources (QJSValue -> Qt Qml).
find_package(Qt6 REQUIRED COMPONENTS Qml)
add_executable(tst_undostack tst_undostack.cpp ${CMAKE_SOURCE_DIR}/src/core/edit/UndoStack.cpp)
target_include_directories(tst_undostack PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_undostack PRIVATE Qt6::Test Qt6::Qml)
set_target_properties(tst_undostack PROPERTIES AUTOMOC ON)
add_test(NAME tst_undostack COMMAND tst_undostack)

# FrameEncode is header-only (Qt Gui): preview_frame image scaling/encoding.
find_package(Qt6 REQUIRED COMPONENTS Gui)
add_executable(tst_frameencode tst_frameencode.cpp)
target_include_directories(tst_frameencode PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_frameencode PRIVATE Qt6::Test Qt6::Gui)
set_target_properties(tst_frameencode PROPERTIES AUTOMOC ON)
add_test(NAME tst_frameencode COMMAND tst_frameencode)

# AudioAnalysis: loudness, clipping, silences, beats (Qt Core only).
add_executable(tst_audioanalysis tst_audioanalysis.cpp ${CMAKE_SOURCE_DIR}/src/core/AudioAnalysis.cpp)
target_include_directories(tst_audioanalysis PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_audioanalysis PRIVATE Qt6::Test Qt6::Core)
target_compile_options(tst_audioanalysis PRIVATE -O2)
set_target_properties(tst_audioanalysis PROPERTIES AUTOMOC ON)
add_test(NAME tst_audioanalysis COMMAND tst_audioanalysis)

# PushPlanner.js is run from the source tree in a QJSEngine.
add_executable(tst_pushplanner tst_pushplanner.cpp)
target_link_libraries(tst_pushplanner PRIVATE Qt6::Test Qt6::Qml)
target_compile_definitions(tst_pushplanner PRIVATE GCS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
set_target_properties(tst_pushplanner PROPERTIES AUTOMOC ON)
add_test(NAME tst_pushplanner COMMAND tst_pushplanner)

# NestedTimelines.js, the same way.
add_executable(tst_nestedtimelines tst_nestedtimelines.cpp)
target_link_libraries(tst_nestedtimelines PRIVATE Qt6::Test Qt6::Qml)
target_compile_definitions(tst_nestedtimelines PRIVATE GCS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
set_target_properties(tst_nestedtimelines PROPERTIES AUTOMOC ON)
add_test(NAME tst_nestedtimelines COMMAND tst_nestedtimelines)

# OtioFormat: OpenTimelineIO export / import (Qt Core only).
add_executable(tst_otio tst_otio.cpp ${CMAKE_SOURCE_DIR}/src/core/OtioFormat.cpp)
target_include_directories(tst_otio PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_otio PRIVATE Qt6::Test Qt6::Core)
set_target_properties(tst_otio PROPERTIES AUTOMOC ON)
add_test(NAME tst_otio COMMAND tst_otio)

# FcpxmlFormat: Final Cut Pro XML export / import (Qt Core only).
add_executable(tst_fcpxml tst_fcpxml.cpp ${CMAKE_SOURCE_DIR}/src/core/FcpxmlFormat.cpp)
target_include_directories(tst_fcpxml PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_fcpxml PRIVATE Qt6::Test Qt6::Core)
set_target_properties(tst_fcpxml PROPERTIES AUTOMOC ON)
add_test(NAME tst_fcpxml COMMAND tst_fcpxml)

# TimelineFile: our own timeline file and import from projects (Qt Core only).
add_executable(tst_timelinefile tst_timelinefile.cpp ${CMAKE_SOURCE_DIR}/src/core/TimelineFile.cpp)
target_include_directories(tst_timelinefile PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_timelinefile PRIVATE Qt6::Test Qt6::Core)
set_target_properties(tst_timelinefile PROPERTIES AUTOMOC ON)
add_test(NAME tst_timelinefile COMMAND tst_timelinefile)

# GpuLoadMonitor: the free memory behind the GPU load (Qt Core only).
add_executable(tst_gpufreememory tst_gpufreememory.cpp ${CMAKE_SOURCE_DIR}/src/core/GpuLoadMonitor.cpp ${CMAKE_SOURCE_DIR}/src/core/GpuLoadMonitor.h)
target_include_directories(tst_gpufreememory PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_gpufreememory PRIVATE Qt6::Test Qt6::Core)
set_target_properties(tst_gpufreememory PROPERTIES AUTOMOC ON)
add_test(NAME tst_gpufreememory COMMAND tst_gpufreememory)

# AI models: the built-in list, the worker's messages, the archive check.
add_executable(tst_aimodels tst_aimodels.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ml/AiCatalogue.cpp ${CMAKE_SOURCE_DIR}/src/core/ml/AiMessage.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ml/AiArchive.cpp)
target_include_directories(tst_aimodels PRIVATE ${CMAKE_SOURCE_DIR}/src ${GIO_INCLUDE_DIRS})
target_link_libraries(tst_aimodels PRIVATE Qt6::Test Qt6::Core ${GIO_LIBRARIES})
target_compile_definitions(tst_aimodels PRIVATE GCS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
set_target_properties(tst_aimodels PROPERTIES AUTOMOC ON)
add_test(NAME tst_aimodels COMMAND tst_aimodels)

# Cameras and lenses.
add_executable(tst_cameralist tst_cameralist.cpp ${CMAKE_SOURCE_DIR}/src/core/CameraList.cpp ${CMAKE_SOURCE_DIR}/src/core/CameraList.h)
target_include_directories(tst_cameralist PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_cameralist PRIVATE Qt6::Test Qt6::Core)
target_compile_definitions(tst_cameralist PRIVATE GCS_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
set_target_properties(tst_cameralist PROPERTIES AUTOMOC ON)
add_test(NAME tst_cameralist COMMAND tst_cameralist)

# The automatic colour's arithmetic.
add_executable(tst_autolutmath tst_autolutmath.cpp ${CMAKE_SOURCE_DIR}/src/core/ml/AutoLutMath.cpp)
target_include_directories(tst_autolutmath PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_autolutmath PRIVATE Qt6::Test Qt6::Gui)
set_target_properties(tst_autolutmath PROPERTIES AUTOMOC ON)
add_test(NAME tst_autolutmath COMMAND tst_autolutmath)

# Transcripts: words to lines, subtitle files.
add_executable(tst_speechlines tst_speechlines.cpp ${CMAKE_SOURCE_DIR}/src/core/speech/SpeechLines.cpp)
target_include_directories(tst_speechlines PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_speechlines PRIVATE Qt6::Test Qt6::Core)
set_target_properties(tst_speechlines PROPERTIES AUTOMOC ON)
add_test(NAME tst_speechlines COMMAND tst_speechlines)

# The arithmetic around the object mask networks.
add_executable(tst_maskmath tst_maskmath.cpp ${CMAKE_SOURCE_DIR}/src/core/ml/MaskMath.cpp ${CMAKE_SOURCE_DIR}/src/core/ml/MaskStore.cpp
    ${CMAKE_SOURCE_DIR}/src/core/gl/gstobjectmask.c)
target_include_directories(tst_maskmath PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_maskmath PRIVATE Qt6::Test Qt6::Gui ${GIO_LIBRARIES})
target_include_directories(tst_maskmath PRIVATE ${GIO_INCLUDE_DIRS})
target_compile_options(tst_maskmath PRIVATE -O2)
set_target_properties(tst_maskmath PROPERTIES AUTOMOC ON)
add_test(NAME tst_maskmath COMMAND tst_maskmath)

# What the timelines use of the recordings' objects
add_executable(tst_objectlinks tst_objectlinks.cpp ${CMAKE_SOURCE_DIR}/src/core/ObjectLinks.cpp ${CMAKE_SOURCE_DIR}/src/core/ObjectFile.cpp ${CMAKE_SOURCE_DIR}/src/core/TrackBetween.cpp ${CMAKE_SOURCE_DIR}/src/core/PictureTurn.cpp ${CMAKE_SOURCE_DIR}/src/core/ml/MaskMath.cpp
    ${CMAKE_SOURCE_DIR}/src/core/ml/MaskStore.cpp ${CMAKE_SOURCE_DIR}/src/core/gl/gstobjectmask.c)
target_include_directories(tst_objectlinks PRIVATE ${CMAKE_SOURCE_DIR}/src ${GIO_INCLUDE_DIRS})
target_link_libraries(tst_objectlinks PRIVATE Qt6::Test Qt6::Gui ${GIO_LIBRARIES})
set_target_properties(tst_objectlinks PROPERTIES AUTOMOC ON)
add_test(NAME tst_objectlinks COMMAND tst_objectlinks)

# The clips made of Track Between nodes (Qt Core only)
add_executable(tst_trackbetween tst_trackbetween.cpp ${CMAKE_SOURCE_DIR}/src/core/TrackBetween.cpp)
target_include_directories(tst_trackbetween PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_trackbetween PRIVATE Qt6::Test Qt6::Core)
set_target_properties(tst_trackbetween PROPERTIES AUTOMOC ON)
add_test(NAME tst_trackbetween COMMAND tst_trackbetween)

# AI models written again with 16-bit numbers
add_executable(tst_halfprecision tst_halfprecision.cpp ${CMAKE_SOURCE_DIR}/src/core/ml/HalfPrecision.cpp ${CMAKE_SOURCE_DIR}/src/core/ml/AttentionParts.cpp)
target_include_directories(tst_halfprecision PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_halfprecision PRIVATE Qt6::Test Qt6::Core)
set_target_properties(tst_halfprecision PROPERTIES AUTOMOC ON)
add_test(NAME tst_halfprecision COMMAND tst_halfprecision)

# The Colour tab's window tracker (no Qt inside)
add_executable(tst_trackmath tst_trackmath.cpp ${CMAKE_SOURCE_DIR}/src/core/TrackMath.cpp)
target_include_directories(tst_trackmath PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_trackmath PRIVATE Qt6::Test)
target_compile_options(tst_trackmath PRIVATE -O2)
set_target_properties(tst_trackmath PROPERTIES AUTOMOC ON)
add_test(NAME tst_trackmath COMMAND tst_trackmath)

# ReportFiles: what is taken out of a problem report, and its .zip (Qt Core only).
add_executable(tst_reportfiles tst_reportfiles.cpp ${CMAKE_SOURCE_DIR}/src/core/ReportFiles.cpp)
target_include_directories(tst_reportfiles PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_reportfiles PRIVATE Qt6::Test Qt6::Core)
set_target_properties(tst_reportfiles PROPERTIES AUTOMOC ON)
add_test(NAME tst_reportfiles COMMAND tst_reportfiles)

# Stabilising: the camera's way out of matches, the calm way, the drawing (no Qt inside)
add_executable(tst_stabmath tst_stabmath.cpp ${CMAKE_SOURCE_DIR}/src/core/stab/StabMath.cpp)
target_include_directories(tst_stabmath PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(tst_stabmath PRIVATE Qt6::Test)
target_compile_options(tst_stabmath PRIVATE -O2)
set_target_properties(tst_stabmath PROPERTIES AUTOMOC ON)
add_test(NAME tst_stabmath COMMAND tst_stabmath)
