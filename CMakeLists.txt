cmake_minimum_required(VERSION 3.22)
project(ConsolaVirtual VERSION 0.1.0 LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 17)

include(FetchContent)
FetchContent_Declare(JUCE
    GIT_REPOSITORY https://github.com/juce-framework/JUCE.git
    GIT_TAG 8.0.4)
FetchContent_MakeAvailable(JUCE)

juce_add_gui_app(ConsolaVirtual PRODUCT_NAME "Consola Virtual")
target_sources(ConsolaVirtual PRIVATE Source/Main.cpp)
target_compile_definitions(ConsolaVirtual PRIVATE
    JUCE_PLUGINHOST_VST3=1
    JUCE_WASAPI=1
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0)

# ASIO opcional: cmake -B build -DASIO_SDK_DIR=C:/SDKs/asiosdk
if(ASIO_SDK_DIR)
    target_compile_definitions(ConsolaVirtual PRIVATE JUCE_ASIO=1)
    target_include_directories(ConsolaVirtual PRIVATE "${ASIO_SDK_DIR}/common")
endif()

target_link_libraries(ConsolaVirtual PRIVATE
    juce::juce_audio_utils
    juce::juce_audio_processors
    juce::juce_recommended_config_flags)
