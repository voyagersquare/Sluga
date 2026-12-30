cmake_minimum_required(VERSION 3.22)

project(Sluga VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Prefer Ninja/parallel builds and clean compile commands
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(SLUGA_BUILD_TESTS "Build Sluga core DSP and engine unit tests" ON)
set(SLUGA_JUCE_DIR "" CACHE PATH "Optional local path to an existing JUCE 8 checkout")
set(SLUGA_RUBBERBAND_DIR "" CACHE PATH "Optional local path to an existing Rubber Band v4.0 checkout")

include(FetchContent)

if(SLUGA_JUCE_DIR AND EXISTS "${SLUGA_JUCE_DIR}/CMakeLists.txt")
    message(STATUS "Using local JUCE from: ${SLUGA_JUCE_DIR}")
    add_subdirectory("${SLUGA_JUCE_DIR}" "${CMAKE_BINARY_DIR}/juce_build" EXCLUDE_FROM_ALL)
else()
    FetchContent_Declare(
        JUCE
        GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
        GIT_TAG        8.0.18-security
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(JUCE)
endif()

if(SLUGA_RUBBERBAND_DIR AND EXISTS "${SLUGA_RUBBERBAND_DIR}/single/RubberBandSingle.cpp")
    message(STATUS "Using local Rubber Band from: ${SLUGA_RUBBERBAND_DIR}")
    set(SLUGA_RB_ROOT "${SLUGA_RUBBERBAND_DIR}")
else()
    FetchContent_Declare(
        RubberBand
        GIT_REPOSITORY https://github.com/breakfastquay/rubberband.git
        GIT_TAG        v4.0.0
        GIT_SHALLOW    TRUE
    )
    FetchContent_MakeAvailable(RubberBand)
    set(SLUGA_RB_ROOT "${rubberband_SOURCE_DIR}")
endif()

# Rubber Band Library R3 v4.0 (GPLv2+ compatible with Sluga's GPLv3/AGPLv3 license)
add_library(SlugaRubberBand STATIC
    "${SLUGA_RB_ROOT}/single/RubberBandSingle.cpp"
)
target_include_directories(SlugaRubberBand PUBLIC
    "${SLUGA_RB_ROOT}"
)
target_compile_definitions(SlugaRubberBand PRIVATE
    NOMINMAX
    _USE_MATH_DEFINES
    _CRT_SECURE_NO_WARNINGS
)
if(MSVC)
    target_compile_options(SlugaRubberBand PRIVATE /MP /W0 /utf-8)
else()
    target_compile_options(SlugaRubberBand PRIVATE -w)
endif()

# Shared compile definitions across core, app, and tests
set(SLUGA_COMMON_DEFS
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_USE_MP3AUDIOFORMAT=1
    JUCE_USE_FLAC=1
    JUCE_USE_OGGVORBIS=1
    JUCE_USE_WINDOWS_MEDIA_FORMAT=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_WASAPI=1
    JUCE_DIRECTSOUND=1
    JUCE_MODAL_LOOPS_PERMITTED=0
    JUCE_STRICT_REFCOUNTEDPOINTER=1
    SLUGA_VERSION_STRING="${PROJECT_VERSION}"
)
if(WIN32)
    list(APPEND SLUGA_COMMON_DEFS JUCE_ASIO=1)
endif()

# =============================================================================
# Core Engine, Services & DSP Library (Model + Services + DSP + Engine + Host)
# =============================================================================
add_library(SlugaCore STATIC
    src/model/MusicTheory.h
    src/model/MusicTheory.cpp
    src/model/DawModel.h
    src/model/DawModel.cpp
    src/model/ProjectSerializer.h
    src/model/ProjectSerializer.cpp
    src/warp/WarpTypes.h
    src/warp/TempoMap.h
    src/warp/TempoMap.cpp
    src/warp/WarpMap.h
    src/warp/WarpMap.cpp
    src/warp/IStretchEngine.h
    src/warp/IStretchEngine.cpp
    src/warp/RePitchEngine.h
    src/warp/RePitchEngine.cpp
    src/warp/TransientAnalyzer.h
    src/warp/TransientAnalyzer.cpp
    src/warp/BeatsEngine.h
    src/warp/BeatsEngine.cpp
    src/warp/SpectralEngine.h
    src/warp/SpectralEngine.cpp
    src/warp/TonesEngine.h
    src/warp/TonesEngine.cpp
    src/warp/TextureEngine.h
    src/warp/TextureEngine.cpp
    src/warp/AudioQuantizer.h
    src/warp/AudioQuantizer.cpp
    src/warp/ClipWarpPlayer.h
    src/warp/ClipWarpPlayer.cpp
    src/warp/StretchCache.h
    src/warp/StretchCache.cpp
    src/services/FileUtils.h
    src/services/FileUtils.cpp
    src/services/PreferencesManager.h
    src/services/PreferencesManager.cpp
    src/services/RecentFilesManager.h
    src/services/RecentFilesManager.cpp
    src/services/ProjectManager.h
    src/services/ProjectManager.cpp
    src/services/AutoSaveService.h
    src/services/AutoSaveService.cpp
    src/services/ImportService.h
    src/services/ImportService.cpp
    src/services/ExportService.h
    src/services/ExportService.cpp
    src/dsp/Instruments.h
    src/dsp/Instruments.cpp
    src/dsp/Effects.h
    src/dsp/Effects.cpp
    src/mixer/MixerTypes.h
    src/mixer/MixerRoutingGraph.h
    src/mixer/MixerRoutingGraph.cpp
    src/mixer/MixerEngine.h
    src/mixer/MixerEngine.cpp
    src/engine/PluginHost.h
    src/engine/PluginHost.cpp
    src/engine/AudioEngine.h
    src/engine/AudioEngine.cpp
)

target_include_directories(SlugaCore PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_definitions(SlugaCore PUBLIC ${SLUGA_COMMON_DEFS})

target_link_libraries(SlugaCore PUBLIC
    juce::juce_audio_basics
    juce::juce_audio_devices
    juce::juce_audio_formats
    juce::juce_audio_processors
    juce::juce_audio_utils
    juce::juce_core
    juce::juce_data_structures
    juce::juce_dsp
    juce::juce_events
    juce::juce_graphics
    juce::juce_gui_basics
    juce::juce_gui_extra
)

target_link_libraries(SlugaCore PRIVATE
    SlugaRubberBand
)

if(MSVC)
    target_compile_options(SlugaCore PRIVATE /MP /W4 /permissive- /utf-8 /wd4100 /wd4244 /wd4324 /wd4458)
else()
    target_compile_options(SlugaCore PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# =============================================================================
# Sluga Desktop Application (Windows 11 / Cross-platform Native DAW)
# =============================================================================
juce_add_gui_app(Sluga
    PRODUCT_NAME "Sluga"
    COMPANY_NAME "VoyagerSquare"
    VERSION "${PROJECT_VERSION}"
    BUNDLE_ID "com.voyagersquare.sluga"
)

target_sources(Sluga PRIVATE
    src/Main.cpp
    src/ui/SlugaLookAndFeel.h
    src/ui/SlugaLookAndFeel.cpp
    src/ui/FileDialogs.h
    src/ui/FileDialogs.cpp
    src/ui/FileMenuController.h
    src/ui/FileMenuController.cpp
    src/ui/TransportBar.h
    src/ui/TransportBar.cpp
    src/ui/InspectorPanel.h
    src/ui/InspectorPanel.cpp
    src/ui/BrowserPanel.h
    src/ui/BrowserPanel.cpp
    src/ui/ArrangementView.h
    src/ui/ArrangementView.cpp
    src/ui/SessionView.h
    src/ui/SessionView.cpp
    src/ui/DeviceChainView.h
    src/ui/DeviceChainView.cpp
    src/ui/PianoRollView.h
    src/ui/PianoRollView.cpp
    src/ui/StepSequencerView.h
    src/ui/StepSequencerView.cpp
    src/ui/ConsoleMixerView.h
    src/ui/ConsoleMixerView.cpp
    src/ui/WarpEditor.h
    src/ui/WarpEditor.cpp
    src/ui/MainComponent.h
    src/ui/MainComponent.cpp
)

if(WIN32)
    target_sources(Sluga PRIVATE
        resources/win/sluga.rc
        resources/win/sluga.manifest
    )
    target_link_libraries(Sluga PRIVATE dwmapi)
endif()

target_compile_definitions(Sluga PRIVATE
    JUCE_APPLICATION_NAME_STRING="$<TARGET_PROPERTY:Sluga,JUCE_PRODUCT_NAME>"
    JUCE_APPLICATION_VERSION_STRING="$<TARGET_PROPERTY:Sluga,JUCE_VERSION>"
)

target_link_libraries(Sluga PRIVATE
    SlugaCore
    juce::juce_recommended_config_flags
    juce::juce_recommended_warning_flags
)

if(MSVC)
    target_compile_options(Sluga PRIVATE /MP /W4 /permissive- /utf-8 /wd4100 /wd4244 /wd4324 /wd4458)
else()
    target_compile_options(Sluga PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

# =============================================================================
# Automated Engine, DSP, File Menu & Warp Unit Tests
# =============================================================================
if(SLUGA_BUILD_TESTS)
    enable_testing()
    juce_add_console_app(SlugaTests
        PRODUCT_NAME "SlugaTests"
    )
    target_sources(SlugaTests PRIVATE
        tests/SlugaTests.cpp
        tests/WarpTests.cpp
        tests/MixerTests.cpp
        tests/WarpBenchAndSamples.h
        tests/WarpBenchAndSamples.cpp
        src/ui/ConsoleMixerView.h
        src/ui/ConsoleMixerView.cpp
        src/ui/WarpEditor.h
        src/ui/WarpEditor.cpp
    )
    target_link_libraries(SlugaTests PRIVATE
        SlugaCore
        juce::juce_recommended_config_flags
    )
    if(MSVC)
        target_compile_options(SlugaTests PRIVATE /MP /W4 /permissive- /utf-8 /wd4100 /wd4244 /wd4324 /wd4458)
    else()
        target_compile_options(SlugaTests PRIVATE -Wall -Wextra -Wno-unused-parameter)
    endif()
    add_test(NAME SlugaUnitTests COMMAND SlugaTests --core)
    add_test(NAME SlugaWarpUnitTests COMMAND SlugaTests --warp)
    add_test(NAME SlugaMixerUnitTests COMMAND SlugaTests --mixer)
endif()
