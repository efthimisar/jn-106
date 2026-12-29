cmake_minimum_required(VERSION 3.22)
project(JN106 VERSION 0.1.0)
set(CMAKE_CXX_STANDARD 17)
if(EXISTS "${CMAKE_SOURCE_DIR}/JUCE/CMakeLists.txt")
  add_subdirectory(JUCE)
else()
  include(FetchContent)
  FetchContent_Declare(juce GIT_REPOSITORY https://github.com/juce-framework/JUCE.git GIT_TAG 8.0.4 GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(juce)
endif()
juce_add_plugin(JN106
  PRODUCT_NAME "JN-106"
  COMPANY_NAME "Prisma Audio"
  BUNDLE_ID com.prismaaudio.jn106
  PLUGIN_MANUFACTURER_CODE PrsA
  PLUGIN_CODE J106
  FORMATS VST3
  IS_SYNTH TRUE
  NEEDS_MIDI_INPUT TRUE
  VST3_CATEGORIES Instrument Synth
  COPY_PLUGIN_AFTER_BUILD FALSE)
file(GLOB ART CONFIGURE_DEPENDS Art/*.png)
juce_add_binary_data(JN106Data SOURCES ${ART} Data/presets.json Data/params.json)
target_sources(JN106 PRIVATE Source/Plugin.cpp Source/Engine.cpp)
target_compile_definitions(JN106 PUBLIC JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0 JUCE_VST3_CAN_REPLACE_VST2=0 JUCE_DISPLAY_SPLASH_SCREEN=0 KR106_SKIP_IDLE_VOICES=1)
target_link_libraries(JN106 PRIVATE JN106Data juce::juce_audio_utils
  PUBLIC juce::juce_recommended_config_flags juce::juce_recommended_lto_flags)
