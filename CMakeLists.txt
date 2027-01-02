cmake_minimum_required(VERSION 3.24)
project(TagoPitch VERSION 1.2.1)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

option(TAGOPITCH_DEV_UI "Load the plugin UI from the Vite dev server (http://localhost:5173) instead of the bundled build" OFF)

# Windows: link the C++ runtime statically. A /MD build from VS 17.10 or newer
# needs msvcp140.dll 14.40+ at runtime and crashes with a null read inside
# msvcp140 (std::mutex lock) on machines that still have an older one, seen in
# a Cubase 12 crash dump of TagoClip with msvcp140 14.34. Static linking removes
# the dependency on whatever runtime the host machine has installed. Set before
# JUCE so every target in the tree uses the same runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_subdirectory(third_party/JUCE)

# AAX (Pro Tools) is macOS only for now. Windows keeps building VST3 only until
# Windows AAX signing is possible.
set(TAGOPITCH_FORMATS AU VST3 Standalone)
if(APPLE)
    list(APPEND TAGOPITCH_FORMATS AAX)
endif()

juce_add_plugin(TagoPitch
    COMPANY_NAME "TagoBeats"
    BUNDLE_ID com.tagobeats.tagopitch
    PLUGIN_MANUFACTURER_CODE Tago
    PLUGIN_CODE TgPt
    FORMATS ${TAGOPITCH_FORMATS}
    PRODUCT_NAME "TagoPitch"
    IS_SYNTH FALSE
    NEEDS_MIDI_INPUT FALSE
    # AAX: JUCE 8 bundles the AAX SDK and wires it up on its own. The identifier
    # must stay stable once a build ships, Pro Tools keys presets and sessions on
    # it. Mono and stereo in/out are declared by
    # TagoPitchProcessor::isBusesLayoutSupported. Signing needs PACE wraptool,
    # see scripts/sign_aax.sh.
    AAX_IDENTIFIER com.tagobeats.tagopitch
    AAX_CATEGORY PitchShift
    NEEDS_WEB_BROWSER TRUE
    NEEDS_WEBVIEW2 TRUE
    MICROPHONE_PERMISSION_ENABLED TRUE
    COPY_PLUGIN_AFTER_BUILD FALSE)

target_sources(TagoPitch PRIVATE
    plugin/PluginProcessor.cpp
    plugin/PluginEditor.cpp)

# signalsmith-stretch engine, vendored 1:1 from the tagodsp prototype for engine parity.
# Same FFT backend as the Python build: Accelerate on Apple.
# SYSTEM keeps the strict warning flags quiet for vendored code we do not touch.
target_include_directories(TagoPitch SYSTEM PRIVATE third_party)
if(APPLE)
    target_compile_definitions(TagoPitch PRIVATE SIGNALSMITH_USE_ACCELERATE ACCELERATE_NEW_LAPACK)
    target_link_libraries(TagoPitch PRIVATE "-framework Accelerate")
endif()
if(WIN32)
    # NEEDS_WEBVIEW2 only links the WebView2 loader lib; this config macro is what
    # actually enables the WebView2 backend (and the resource provider) in juce_gui_extra.
    target_compile_definitions(TagoPitch PRIVATE JUCE_USE_WIN_WEBVIEW2_WITH_STATIC_LINKING=1)
endif()

# Debug symbols for Release on Windows, so a crash dump from a tester can be
# read against the exact build. /OPT:REF and /OPT:ICF keep the optimised
# output that /DEBUG would otherwise turn off.
if(MSVC)
    target_compile_options(TagoPitch PRIVATE /Zi)
    target_link_options(TagoPitch_VST3 PRIVATE /DEBUG /OPT:REF /OPT:ICF)
endif()

# The bundled UI: ui/webui.zip is produced by scripts/build-ui.sh from the Vite build.
if(NOT TAGOPITCH_DEV_UI AND NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ui/webui.zip")
    message(FATAL_ERROR "ui/webui.zip missing. Run scripts/build-ui.sh first or configure with -DTAGOPITCH_DEV_UI=ON.")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/ui/webui.zip")
    juce_add_binary_data(TagoPitchAssets SOURCES ui/webui.zip)
else()
    juce_add_binary_data(TagoPitchAssets SOURCES cmake/empty_webui.zip)
endif()

target_compile_definitions(TagoPitch PRIVATE
    JUCE_WEB_BROWSER=1
    JUCE_USE_CURL=0
    JUCE_VST3_CAN_REPLACE_VST2=0
    TAGOPITCH_DEV_UI=$<BOOL:${TAGOPITCH_DEV_UI}>)

target_link_libraries(TagoPitch
    PRIVATE
        TagoPitchAssets
        juce::juce_audio_utils
        juce::juce_gui_extra
        juce::juce_dsp
    PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_lto_flags
        juce::juce_recommended_warning_flags)

# Dev tools, not shipped. Opt in with -DTAGOPITCH_BUILD_TOOLS=ON:
# the offline render CLI for the delta comparison against the Python prototype
# and the two bypass tests.
option(TAGOPITCH_BUILD_TOOLS "Build the offline render CLI and the bypass tests" OFF)
if(TAGOPITCH_BUILD_TOOLS)
    juce_add_console_app(TagoPitchRender PRODUCT_NAME "TagoPitchRender")
    target_sources(TagoPitchRender PRIVATE tools/render_cli.cpp)
    target_include_directories(TagoPitchRender SYSTEM PRIVATE third_party)
    target_compile_definitions(TagoPitchRender PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        SIGNALSMITH_USE_ACCELERATE
        ACCELERATE_NEW_LAPACK)
    target_link_libraries(TagoPitchRender PRIVATE
        juce::juce_audio_formats
        juce::juce_dsp
        "-framework Accelerate"
        PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

    # Bypass through the real processor: alignment, switching, bit-exact audio.
    # No editor is created, but its sources have to link.
    juce_add_console_app(TagoPitchBypassTest PRODUCT_NAME "TagoPitchBypassTest")
    target_sources(TagoPitchBypassTest PRIVATE
        tools/bypass_test.cpp
        plugin/PluginProcessor.cpp
        plugin/PluginEditor.cpp)
    target_include_directories(TagoPitchBypassTest SYSTEM PRIVATE third_party)
    target_compile_definitions(TagoPitchBypassTest PRIVATE
        JUCE_WEB_BROWSER=1
        JUCE_USE_CURL=0
        TAGOPITCH_DEV_UI=0
        SIGNALSMITH_USE_ACCELERATE
        ACCELERATE_NEW_LAPACK
        JucePlugin_Name="TagoPitch")
    target_link_libraries(TagoPitchBypassTest PRIVATE
        TagoPitchAssets
        juce::juce_audio_utils
        juce::juce_gui_extra
        juce::juce_dsp
        "-framework Accelerate"
        PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

    # Bypass of a built VST3, loaded and switched through a host.
    juce_add_console_app(TagoPitchVst3BypassTest PRODUCT_NAME "TagoPitchVst3BypassTest")
    target_sources(TagoPitchVst3BypassTest PRIVATE tools/vst3_bypass_test.cpp)
    target_compile_definitions(TagoPitchVst3BypassTest PRIVATE
        JUCE_WEB_BROWSER=0
        JUCE_USE_CURL=0
        JUCE_PLUGINHOST_VST3=1)
    target_link_libraries(TagoPitchVst3BypassTest PRIVATE
        juce::juce_audio_processors
        PUBLIC
        juce::juce_recommended_config_flags
        juce::juce_recommended_warning_flags)

    # Bypass switch of a built AU, driven from outside like a host does. Needs
    # no JUCE, only the path of a TagoPitch.component.
    add_executable(TagoPitchAuBypassProbe tools/au_bypass_probe.mm)
    target_compile_options(TagoPitchAuBypassProbe PRIVATE -fobjc-arc -Wall -Wno-deprecated-declarations)
    target_link_libraries(TagoPitchAuBypassProbe PRIVATE
        "-framework Cocoa" "-framework WebKit" "-framework AudioToolbox" "-framework AudioUnit" "-framework CoreAudio")
endif()
