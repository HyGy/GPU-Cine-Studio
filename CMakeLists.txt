cmake_minimum_required(VERSION 3.16)
# C needed for src/core/gl/gstgllut3d.c - a plain-C GStreamer GstGLFilter
# element (GStreamer's own plugin convention is C; no reason to force it
# through a C++ compiler instead).
project(gpu-cine-studio LANGUAGES CXX C)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Date-based version: YYYYMMDD
# Override with: cmake -DBUILD_VERSION=20251125 ..
if(NOT DEFINED BUILD_VERSION)
    # Automatic version from current date
    string(TIMESTAMP PROJECT_VERSION "%Y%m%d" UTC)
    message(STATUS "Auto-generated version: ${PROJECT_VERSION}")
else()
    set(PROJECT_VERSION "${BUILD_VERSION}")
    message(STATUS "Using fixed version: ${PROJECT_VERSION}")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# Find required packages
find_package(Qt6 REQUIRED COMPONENTS Core Widgets Qml Quick QuickControls2 Multimedia Network DBus)
# libX11 is loaded at runtime (src/core/X11ThreadInit.cpp), not linked: the app
# must start on pure native-Wayland systems without it.
find_package(PkgConfig REQUIRED)

# Optional private GStreamer prefix (e.g. one built by
# scripts/build-gstreamer.sh). -DGCS_GST_PREFIX=... or the GCS_GST_PREFIX
# environment variable; empty = whatever pkg-config finds (system GStreamer,
# or PKG_CONFIG_PATH if you set it yourself). A non-empty environment variable
# wins over the cached value.
set(GCS_GST_PREFIX "" CACHE PATH "GStreamer install prefix to build against (empty = pkg-config default)")
if(NOT "$ENV{GCS_GST_PREFIX}" STREQUAL "")
    set(GCS_GST_PREFIX "$ENV{GCS_GST_PREFIX}" CACHE PATH "GStreamer install prefix to build against (empty = pkg-config default)" FORCE)
endif()
if(GCS_GST_PREFIX)
    file(GLOB _gcs_gst_pc_dirs LIST_DIRECTORIES true
        "${GCS_GST_PREFIX}/lib/*/pkgconfig" "${GCS_GST_PREFIX}/lib64/pkgconfig" "${GCS_GST_PREFIX}/lib/pkgconfig")
    if(NOT _gcs_gst_pc_dirs)
        message(FATAL_ERROR "GCS_GST_PREFIX=${GCS_GST_PREFIX}: no pkgconfig directory found under it")
    endif()
    string(REPLACE ";" ":" _gcs_gst_pc_path "${_gcs_gst_pc_dirs}")
    set(ENV{PKG_CONFIG_PATH} "${_gcs_gst_pc_path}:$ENV{PKG_CONFIG_PATH}")
endif()
# pkg_check_modules() caches its result - redo the lookup when the prefix
# changes between configure runs.
if(NOT "${GCS_GST_PREFIX}" STREQUAL "${_GCS_GST_PREFIX_USED}")
    unset(__pkg_config_checked_GST CACHE)
    set(_GCS_GST_PREFIX_USED "${GCS_GST_PREFIX}" CACHE INTERNAL "")
endif()

pkg_check_modules(GST REQUIRED
    gstreamer-1.0>=1.20
    gstreamer-video-1.0
    gstreamer-audio-1.0
    gstreamer-gl-1.0
    gstreamer-app-1.0
    gstreamer-pbutils-1.0
    gst-editing-services-1.0
)
message(STATUS "GStreamer ${GST_gstreamer-1.0_VERSION} headers/libs from: ${GST_LIBRARY_DIRS}")

# gdk-pixbuf: image decoding of the "gccoverlay" GPU image overlay
# (src/core/gl/gstgloverlay.c) - the same decoder gst's gdkpixbufoverlay uses.
pkg_check_modules(GDKPIXBUF REQUIRED gdk-pixbuf-2.0)

# gio: unpacking of downloaded archives (src/core/ml/AiArchive.cpp). Comes
# with glib, which GStreamer needs anyway.
pkg_check_modules(GIO REQUIRED gio-2.0)

# pango: the fonts a title can have (src/core/TitleFonts.cpp); GStreamer's
# text elements draw with it.
pkg_check_modules(PANGO REQUIRED pangocairo fontconfig)

# Source files
set(SOURCES
    src/main.cpp
    src/core/VideoEngine.cpp
    src/core/TimelineEngine.cpp
    src/core/AssetLoader.cpp
    src/core/Timeline.cpp
    src/core/VideoClip.cpp
    src/core/Exporter.cpp
    src/core/ProjectBinModel.cpp
    src/core/BinSectionModel.cpp
    src/core/BinFilterModel.cpp
    src/core/UpdateChecker.cpp
    src/core/MetadataExtractor.cpp
    src/core/BackendManager.cpp
    src/core/RenderEngine.cpp
    src/core/GlDisplay.cpp
    src/core/CacheManager.cpp
    src/core/LinkedProxies.cpp
    src/core/HangWatchdog.cpp
    src/core/RunLog.cpp
    src/core/DesktopPortal.cpp
    src/core/ReportFiles.cpp
    src/core/ProblemReport.cpp
    src/core/ShortcutManager.cpp
    src/core/ScrubAudio.cpp
    src/core/WaveformGenerator.cpp
    src/core/ProxyGenerator.cpp
    src/core/CodecCheck.cpp
    src/core/ProxyAssets.cpp
    src/core/ClipThumbnailer.cpp
    src/core/MediaFrames.cpp
    src/core/AudioAnalysis.cpp
    src/core/ScopeEngine.cpp
    src/core/StillGallery.cpp
    src/core/SubtitlePainter.cpp
    src/core/LutLibrary.cpp
    src/core/ColourMatte.cpp
    src/core/TrackMath.cpp
    src/core/WindowTracker.cpp
    src/core/MediaAvailability.cpp
    src/core/GpuLoadMonitor.cpp
    src/core/ClipBuilder.cpp
    src/core/NestedSource.cpp
    src/core/SeekFrame.cpp
    src/core/ClipEffects.cpp
    src/core/ObjectLinks.cpp
    src/core/ObjectFile.cpp
    src/core/PictureTurn.cpp
    src/core/GradeKeys.cpp
    src/core/NodeThumbs.cpp
    src/core/TitleClips.cpp
    src/core/TitleFonts.cpp
    src/core/TitleHighlighter.cpp
    src/core/KdenliveImporter.cpp
    src/core/OtioFormat.cpp
    src/core/FcpxmlFormat.cpp
    src/core/FileWatch.cpp
    src/core/TimelineFile.cpp
    src/core/GesTransitions.cpp
    src/core/ProfileStore.cpp
    src/core/ProjectSettings.cpp
    src/core/TestApiServer.cpp
    src/core/edit/UndoStack.cpp
    src/core/edit/EditCommands.cpp
    src/core/edit/EffectParamInfo.cpp
    src/core/ai/ToolRegistry.cpp
    src/core/ai/FrameGrabber.cpp
    src/core/ai/AiControl.cpp
    src/core/ai/TimelineQueries.cpp
    src/core/ai/MediaTools.cpp
    src/core/ai/AudioTools.cpp
    src/core/ai/BinFrames.cpp
    src/core/ai/TranscriptTools.cpp
    src/core/ai/StudioTools.cpp
    src/core/ai/ProjectTools.cpp
    src/core/ai/MediaColour.cpp
    src/core/CameraList.cpp
    src/core/ml/AiArchive.cpp
    src/core/ml/AiCatalogue.cpp
    src/core/ml/AiDownload.cpp
    src/core/ml/AiMessage.cpp
    src/core/ml/AiModels.cpp
    src/core/ml/AiStore.cpp
    src/core/ml/AiWorker.cpp
    src/core/ml/AiWorkerHost.cpp
    src/core/ml/AutoColour.cpp
    src/core/ml/ObjectMask.cpp
    src/core/ml/PictureParts.cpp
    src/core/stab/StabMath.cpp
    src/core/stab/Stabiliser.cpp
    src/core/ml/MaskMath.cpp
    src/core/ml/HalfPrecision.cpp
    src/core/ml/AttentionParts.cpp
    src/core/ml/SamMemory.cpp
    src/core/ml/MaskStore.cpp
    src/core/ml/MaskEdges.cpp
    src/core/ml/MaskTracker.cpp
    src/core/ml/AutoLutMath.cpp
    src/core/speech/SafetensorsModel.cpp
    src/core/SharedStorage.cpp
    src/core/speech/Speech.cpp
    src/core/MemoryTrim.cpp
    src/core/speech/SpeechLines.cpp
    src/core/speech/SpeechWorker.cpp
    src/core/voice/CleanVoice.cpp
    src/core/voice/VoiceWorker.cpp
    src/core/Theme.cpp
    src/core/ColorSchemeWatcher.cpp
    src/core/X11ThreadInit.cpp
    src/core/gl/gstgllut3d.c
    src/core/gl/gstglcurves.c
    src/core/gl/gstglgrade.c
    src/core/cpu/gstcsgrade.c
    src/core/gl/gstobjectmask.c
    src/core/gl/gstgradepicture.c
    src/core/GradePictureLoader.cpp
    src/core/gl/gstglgradegraph.c
    src/core/cpu/gstcsgradegraph.c
    src/core/cpu/gstcsvoice.c
    src/core/cpu/gstcut.c
    src/core/CutLayer.cpp
    src/core/TrackBetween.cpp
    src/core/cpu/gstcsrgbtoyuv.c
    src/core/gl/gstglbrightcontrast.c
    src/core/gl/gstglbalance.c
    src/core/gl/gstglgamma.c
    src/core/gl/gstglunpremultiply.c
    src/core/gl/gstgloverlay.c
    src/core/gl/gstglchroma.c
    src/core/gl/gstglwipe.c
    src/core/gl/wipemask/gstmask.c
    src/core/gl/wipemask/barboxwipes.c
    src/core/gl/wipemask/paint.c
    src/ui/VideoOutput.cpp
)

set(HEADERS
    src/core/VideoEngine.h
    src/core/TimelineEngine.h
    src/core/AssetLoader.h
    src/core/Timeline.h
    src/core/VideoClip.h
    src/core/Exporter.h
    src/core/ProjectBinModel.h
    src/core/BinSectionModel.h
    src/core/BinFilterModel.h
    src/core/UpdateChecker.h
    src/core/MetadataExtractor.h
    src/core/BackendManager.h
    src/core/RenderEngine.h
    src/core/CacheManager.h
    src/core/LinkedProxies.h
    src/core/HangWatchdog.h
    src/core/RunLog.h
    src/core/DesktopPortal.h
    src/core/ReportFiles.h
    src/core/ProblemReport.h
    src/core/ShortcutManager.h
    src/core/ScrubAudio.h
    src/core/WaveformGenerator.h
    src/core/ProxyGenerator.h
    src/core/ProxyAssets.h
    src/core/ClipThumbnailer.h
    src/core/MediaFrames.h
    src/core/ScopeEngine.h
    src/core/StillGallery.h
    src/core/SubtitlePainter.h
    src/core/LutLibrary.h
    src/core/ColourMatte.h
    src/core/TrackMath.h
    src/core/WindowTracker.h
    src/core/MediaAvailability.h
    src/core/GpuLoadMonitor.h
    src/core/ClipBuilder.h
    src/core/NestedSource.h
    src/core/SeekFrame.h
    src/core/TimelineClip.h
    src/core/ClipEffects.h
    src/core/ObjectLinks.h
    src/core/ObjectFile.h
    src/core/NodeThumbs.h
    src/core/TitleClips.h
    src/core/TitleFonts.h
    src/core/TitleHighlighter.h
    src/core/KdenliveImporter.h
    src/core/OtioFormat.h
    src/core/FcpxmlFormat.h
    src/core/FileWatch.h
    src/core/TimelineFile.h
    src/core/LocalPath.h
    src/core/MediaTimecode.h
    src/core/GesTransitions.h
    src/core/ProfileStore.h
    src/core/ProjectSettings.h
    src/core/GlWorkload.h
    src/core/TestApiServer.h
    src/core/edit/UndoStack.h
    src/core/edit/EditCommands.h
    src/core/edit/EffectParamInfo.h
    src/core/ai/ToolRegistry.h
    src/core/ai/FrameGrabber.h
    src/core/ai/FrameEncode.h
    src/core/ai/AiControl.h
    src/core/ai/TimelineQueries.h
    src/core/ai/MediaTools.h
    src/core/ai/AudioTools.h
    src/core/ai/BinFrames.h
    src/core/ai/TranscriptTools.h
    src/core/ai/StudioTools.h
    src/core/ai/ProjectTools.h
    src/core/AudioAnalysis.h
    src/core/ai/MediaColour.h
    src/core/ml/AiArchive.h
    src/core/CameraList.h
    src/core/ml/AiCatalogue.h
    src/core/ml/AiDownload.h
    src/core/ml/AiMessage.h
    src/core/ml/AiModels.h
    src/core/ml/AiStore.h
    src/core/ml/AiWorker.h
    src/core/ml/AiWorkerHost.h
    src/core/ml/AutoColour.h
    src/core/ml/ObjectMask.h
    src/core/ml/PictureParts.h
    src/core/stab/StabMath.h
    src/core/stab/Stabiliser.h
    src/core/ml/MaskMath.h
    src/core/ml/HalfPrecision.h
    src/core/ml/AttentionParts.h
    src/core/ml/SamMemory.h
    src/core/ml/MaskStore.h
    src/core/ml/MaskEdges.h
    src/core/ml/MaskTracker.h
    src/core/ml/SamFamily.h
    src/core/ml/Protobuf.h
    src/core/ml/AutoLutMath.h
    src/core/speech/SafetensorsModel.h
    src/core/SharedStorage.h
    src/core/speech/Speech.h
    src/core/speech/SpeechLines.h
    src/core/speech/SpeechWorker.h
    src/core/voice/CleanVoice.h
    src/core/voice/VoiceWorker.h
    src/core/Theme.h
    src/core/ColorSchemeWatcher.h
    src/core/gl/gstgllut3d.h
    src/core/gl/gstglcurves.h
    src/core/gl/gstcurvecommon.h
    src/core/gl/gstgradecommon.h
    src/core/gl/gstglgrade.h
    src/core/cpu/gstcsgrade.h
    src/core/gl/gstglgradegraph.h
    src/core/cpu/gstcsgradegraph.h
    src/core/cpu/gstcsvoice.h
    src/core/cpu/gstcut.h
    src/core/CutLayer.h
    src/core/TrackBetween.h
    src/core/cpu/gstcsrgbtoyuv.h
    src/core/gl/gstgradegraphcommon.h
    src/core/gl/gstgradefxcommon.h
    src/core/gl/gstobjectmask.h
    src/core/gl/gstgradepicture.h
    src/core/GradePictureLoader.h
    src/core/gl/gstlut3dcommon.h
    src/core/gl/gstglbrightcontrast.h
    src/core/gl/gstglbalance.h
    src/core/gl/gstglgamma.h
    src/core/gl/gstglunpremultiply.h
    src/core/gl/gstgloverlay.h
    src/core/gl/gstglyuvcommon.h
    src/core/gl/gstglchroma.h
    src/core/gl/gstglwipe.h
    src/ui/VideoOutput.h
)

# MCP protocol/transport/relay (MCP phase 2): Qt Core + Network only, no
# GUI/GStreamer - shared by the app, the `--mcp` stdio relay mode and the
# unit tests (tests/unit, GCS_BUILD_TESTS).
add_library(gcs_mcp_common STATIC
    src/core/ai/McpCommon.cpp
    src/core/ai/McpCommon.h
    src/core/ai/McpSession.cpp
    src/core/ai/McpSession.h
    src/core/ai/McpSocketServer.cpp
    src/core/ai/McpSocketServer.h
    src/core/ai/McpRelay.cpp
    src/core/ai/McpRelay.h
    src/core/ai/ToolCall.h
    src/core/ai/SchemaCheck.cpp
    src/core/ai/SchemaCheck.h
    src/core/ai/TimeFmt.h
)
target_include_directories(gcs_mcp_common PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(gcs_mcp_common PUBLIC Qt6::Core Qt6::Network)

# Qt resources
set(RESOURCES
    src/resources.qrc
    src/core/ai/schemas.qrc
    src/core/ml/ml.qrc
    src/core/speech/speech.qrc
)

# Executable
add_executable(${PROJECT_NAME}
    ${SOURCES}
    ${HEADERS}
    ${RESOURCES}
)

# The scope binning loops touch every pixel of the frame; a build without
# CMAKE_BUILD_TYPE has no optimisation at all, which makes them 2.5x slower.
if(NOT MSVC)
    set_source_files_properties(src/core/ScopeEngine.cpp PROPERTIES COMPILE_OPTIONS "-O2")
    set_source_files_properties(src/core/StillGallery.cpp PROPERTIES COMPILE_OPTIONS "-O2")
    set_source_files_properties(src/core/AudioAnalysis.cpp PROPERTIES COMPILE_OPTIONS "-O2")
    set_source_files_properties(src/core/ObjectLinks.cpp src/core/ml/AutoLutMath.cpp src/core/ml/MaskMath.cpp src/core/ml/ObjectMask.cpp src/core/ml/PictureParts.cpp src/core/stab/StabMath.cpp src/core/stab/Stabiliser.cpp src/core/ml/MaskEdges.cpp src/core/ml/MaskStore.cpp src/core/ml/HalfPrecision.cpp src/core/ml/SamMemory.cpp PROPERTIES COMPILE_OPTIONS "-O2")
    set_source_files_properties(src/core/ColourMatte.cpp src/core/TrackMath.cpp src/core/WindowTracker.cpp PROPERTIES COMPILE_OPTIONS "-O2")
    # the colour grade in CPU mode: per-pixel float maths
    set_source_files_properties(src/core/cpu/gstcsgradegraph.c src/core/cpu/gstcsgrade.c src/core/gl/gstobjectmask.c PROPERTIES COMPILE_OPTIONS "-O2")
endif()

# Exposed to QML via BackendManager::appVersion() for the title bar.
target_compile_definitions(${PROJECT_NAME} PRIVATE
    APP_VERSION="${PROJECT_VERSION}"
    # where scripts/build-whisper.sh puts whisper.cpp; an installed program has
    # it in ../lib/gpu-cine-studio/whisper
    GCS_WHISPER_DEV_DIR="${CMAKE_SOURCE_DIR}/external_libs/whisper"
    GCS_CAMERAS_DEV_DIR="${CMAKE_SOURCE_DIR}/data/cameras"      # installed: ../share/gpu-cine-studio/cameras
    GCS_TINYASR_DEV_DIR="${CMAKE_SOURCE_DIR}/external_libs/tinyasr"     # scripts/build-tinyasr.sh
)

# Include directories
target_include_directories(${PROJECT_NAME} PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${GST_INCLUDE_DIRS}
    ${GDKPIXBUF_INCLUDE_DIRS}
    ${GIO_INCLUDE_DIRS}
    ${PANGO_INCLUDE_DIRS}
)

# Link libraries
target_link_libraries(${PROJECT_NAME} PRIVATE
    gcs_mcp_common
    Qt6::Core
    Qt6::Widgets
    Qt6::Qml
    Qt6::Quick
    Qt6::QuickControls2
    Qt6::Network
    Qt6::DBus
    ${CMAKE_DL_LIBS}
    ${GST_LIBRARIES}
    ${GDKPIXBUF_LIBRARIES}
    ${GIO_LIBRARIES}
    ${PANGO_LIBRARIES}
)

# Add GStreamer library directories
target_link_directories(${PROJECT_NAME} PRIVATE
    ${GST_LIBRARY_DIRS}
    ${GDKPIXBUF_LIBRARY_DIRS}
)

# A private GStreamer prefix (GCS_GST_PREFIX): its libraries carry no
# RUNPATH of their own, and a DT_RUNPATH on the executable is only searched
# for the executable's DIRECT dependencies - libges -> libgstvalidate (and
# any gst lib the app does not link itself) was then not found, or resolved
# to the SYSTEM GStreamer, whenever the binary ran without LD_LIBRARY_PATH
# (e.g. `gpu-cine-studio --mcp` spawned by an MCP client). DT_RPATH (old
# dtags) of the executable is searched for every object in the process
# that has no DT_RUNPATH of its own, so the whole private prefix resolves.
# Same directory list CMake already puts into the build RPATH.
if(GCS_GST_PREFIX)
    target_link_options(${PROJECT_NAME} PRIVATE "LINKER:--disable-new-dtags")
endif()

# Unit tests (Qt Test, ctest). Off by default: no Qt6::Test dependency for
# normal builds.
option(GCS_BUILD_TESTS "Build the unit tests in tests/unit" OFF)
if(GCS_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests/unit)
endif()

# Install target
install(TARGETS ${PROJECT_NAME}
    RUNTIME DESTINATION bin
)

# whisper.cpp (scripts/build-whisper.sh), when it was built
install(DIRECTORY external_libs/whisper/ DESTINATION lib/gpu-cine-studio/whisper USE_SOURCE_PERMISSIONS OPTIONAL)
# TinyASR (scripts/build-tinyasr.sh), the same
install(DIRECTORY external_libs/tinyasr/ DESTINATION lib/gpu-cine-studio/tinyasr USE_SOURCE_PERMISSIONS OPTIONAL)

install(DIRECTORY data/cameras/ DESTINATION share/gpu-cine-studio/cameras)

# Install desktop file (Linux)
if(UNIX AND NOT APPLE)
    install(FILES packaging/gpu-cine-studio.desktop
        DESTINATION share/applications
    )
    install(FILES packaging/gpu-cine-studio.png
        DESTINATION share/icons/hicolor/256x256/apps
    )
    # (the PNG is made from this: inkscape src/icons/app_icon.svg -w 256 -h 256 -o ...)
    install(FILES src/icons/app_icon.svg
        DESTINATION share/icons/hicolor/scalable/apps RENAME gpu-cine-studio.svg
    )
endif()

# CPack configuration for DEB packages
set(CPACK_PACKAGE_NAME "gpu-cine-studio")
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_CONTACT "your-email@example.com")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "GPU Cine Studio - Hardware-accelerated video editor")
set(CPACK_PACKAGE_DESCRIPTION "A lightweight video editor with NVIDIA/Intel/AMD GPU hardware acceleration support for decoding and encoding.")
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libqt6core6, libqt6widgets6, libqt6qml6, libqt6dbus6, libgstreamer1.0-0, gstreamer1.0-plugins-base, gstreamer1.0-plugins-good, gstreamer1.0-plugins-bad, gstreamer1.0-gl, frei0r-plugins, libgdk-pixbuf-2.0-0")
# frei0r-plugins: provides the actual frei0r .so effect libraries (incl.
# select0r, used by the "colorkey" ClipEffects type via gst-plugins-bad's
# frei0r wrapper, gstreamer1.0-plugins-bad's libgstfrei0r.so - that wrapper
# alone does nothing without this package, since it dynamically discovers
# effects from frei0r's own search path (/usr/lib/frei0r-1 by default) at
# runtime rather than linking them in. See TODO.txt.
set(CPACK_DEBIAN_PACKAGE_SECTION "video")
set(CPACK_GENERATOR "DEB")

include(CPack)
