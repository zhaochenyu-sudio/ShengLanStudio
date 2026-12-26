cmake_minimum_required(VERSION 3.22)
project(ShengLanStudio VERSION 3.0.1 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

add_subdirectory(third_party/juce/JUCE)

set(JUCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/juce/JUCE")
set(ORT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/onnxruntime/onnxruntime-win-x64-1.24.4-dml")

juce_add_gui_app(ShengLanStudio
    PRODUCT_NAME "声澜 Studio"
    COMPANY_NAME "ShengLan Studio"
    VERSION 3.0.1
    BUNDLE_ID studio.shenglan.v2
)

target_sources(ShengLanStudio PRIVATE
    Source/Main.cpp
    Source/AppModel.h
    Source/ProjectStore.h
    Source/ProjectStore.cpp
    Source/AlsImporter.h
    Source/AlsImporter.cpp
    Source/AlsExporter.h
    Source/AlsExporter.cpp
    Source/Dsp.h
    Source/Dsp.cpp
    Source/LocalComposer.h
    Source/LocalComposer.cpp
    Source/Neural.h
    Source/Neural.cpp
    Source/DjRemix.h
    Source/DjRemix.cpp
    Source/AudioEngine.h
    Source/AudioEngine.cpp
    Source/AudioAnalysis.h
    Source/AudioAnalysis.cpp
    Source/VstHost.h
    Source/VstHost.cpp
    Source/AiMixer.h
    Source/AiMixer.cpp
    Source/MidiControl.h
    Source/MidiControl.cpp
    Source/SpecialistRuntime.h
    Source/SpecialistRuntime.cpp
    Source/Exporter.h
    Source/Exporter.cpp
    Source/UI/Theme.h
    Source/UI/Theme.cpp
    Source/UI/ArrangementView.h
    Source/UI/ArrangementView.cpp
    Source/UI/ClipEditor.h
    Source/UI/ClipEditor.cpp
    Source/UI/LiveView.h
    Source/UI/LiveView.cpp
    Source/UI/Panels.h
    Source/UI/Panels.cpp
    Source/UI/DeviceChain.h
    Source/UI/DeviceChain.cpp
    Source/UI/RemixUi.h
    Source/UI/RemixUi.cpp
    Source/UI/StageMode.h
    Source/UI/StageMode.cpp
    Source/UI/MainComponent.h
    Source/UI/MainComponent.cpp
)

target_include_directories(ShengLanStudio PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/Source"
    "${ORT_DIR}/include"
)

target_compile_definitions(ShengLanStudio PRIVATE
    JUCE_WEB_BROWSER=0
    JUCE_USE_CURL=0
    JUCE_USE_WINRT_MIDI=0
    JUCE_DISPLAY_SPLASH_SCREEN=0
    JUCE_REPORT_APP_USAGE=0
    JUCE_MODAL_LOOPS_PERMITTED=1
    JUCE_PLUGINHOST_VST3=1
    JUCE_PLUGINHOST_AU=0
    JUCE_PLUGINHOST_LADSPA=0
    JUCE_ASIO=1
    JUCE_WASAPI=1
    JUCE_DIRECTSOUND=1
    JUCE_APPLICATION_NAME_STRING="声澜 Studio"
    JUCE_APPLICATION_VERSION_STRING="3.0.1"
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    SHENGLAN_VERSION="3.0.1"
)

if(MSVC)
    target_compile_options(ShengLanStudio PRIVATE /utf-8 /MP /bigobj /W3 /wd4244 /wd4267 /wd4305 /wd4996)
endif()

target_link_directories(ShengLanStudio PRIVATE "${ORT_DIR}/lib")
target_link_libraries(ShengLanStudio PRIVATE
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
    onnxruntime
    winmm
    shell32
    ole32
    ws2_32
)

# 运行时资源：模型与 ONNX Runtime DLL 放到可执行文件旁
add_custom_command(TARGET ShengLanStudio POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ShengLanStudio>/models"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/Models/mix_v0.json" "$<TARGET_FILE_DIR:ShengLanStudio>/models/mix_v0.json"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/Models/nmp.onnx" "$<TARGET_FILE_DIR:ShengLanStudio>/models/nmp.onnx"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/Models/htdemucs_fp16weights.onnx" "$<TARGET_FILE_DIR:ShengLanStudio>/models/htdemucs_fp16weights.onnx"
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/Models/whisper" "$<TARGET_FILE_DIR:ShengLanStudio>/models/whisper"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ORT_DIR}/lib/onnxruntime.dll" "$<TARGET_FILE_DIR:ShengLanStudio>/onnxruntime.dll"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ORT_DIR}/lib/onnxruntime_providers_shared.dll" "$<TARGET_FILE_DIR:ShengLanStudio>/onnxruntime_providers_shared.dll"
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ShengLanStudio>/Resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/Resources/als_template.xml" "$<TARGET_FILE_DIR:ShengLanStudio>/Resources/als_template.xml"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/Resources/als_clips.xml" "$<TARGET_FILE_DIR:ShengLanStudio>/Resources/als_clips.xml"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_CURRENT_SOURCE_DIR}/Resources/als_devices.xml" "$<TARGET_FILE_DIR:ShengLanStudio>/Resources/als_devices.xml"
)

set_property(DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR} PROPERTY VS_STARTUP_PROJECT ShengLanStudio)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/Models/specialist")
    add_custom_command(TARGET ShengLanStudio POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:ShengLanStudio>/models/specialist"
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_CURRENT_SOURCE_DIR}/Models/specialist" "$<TARGET_FILE_DIR:ShengLanStudio>/models/specialist"
    )
endif()

