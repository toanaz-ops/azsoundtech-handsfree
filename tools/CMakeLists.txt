# HandsFreeSnapshot -- renders the console to PNG with no window.
#
# A plain add_executable rather than a juce_add_gui_app: it has no bundle, no
# resources and no JuceHeader.h, and it compiles the SAME sources the app and
# the test binary do (HANDSFREE_CORE_SOURCES, defined in the root list).
add_executable(HandsFreeSnapshot
    snapshot.cpp
)

target_sources(HandsFreeSnapshot PRIVATE
    ${HANDSFREE_CORE_SOURCES}
)

target_include_directories(HandsFreeSnapshot PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)

# The staged assist-model confirm shot reads tests/fixtures/classifier-assist-fixture-v1.json.
target_compile_definitions(HandsFreeSnapshot PRIVATE HANDSFREE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

# Same module set as the test target, for the same reasons documented there:
# AudioEngine needs juce_audio_devices, Detector needs juce_dsp, and the
# LookAndFeel and PNG writer come with juce_gui_basics/juce_graphics.
target_link_libraries(HandsFreeSnapshot PRIVATE
    HandsFreeFonts
    HandsFreeModels
    melatonin_blur
    az_host_settings
    az_rtneural_headers
    juce::juce_audio_devices
    juce::juce_gui_basics
    juce::juce_cryptography
    juce::juce_dsp
    juce::juce_recommended_config_flags
)

# HandsFreeSnapshot compiles HANDSFREE_CORE_SOURCES, which now includes
# CopilotCredentialStore (CryptProtectData / CryptUnprotectData).
if(WIN32)
    target_link_libraries(HandsFreeSnapshot PRIVATE crypt32)
endif()

if(MSVC)
    target_compile_definitions(HandsFreeSnapshot PRIVATE
        _CRT_SECURE_NO_WARNINGS
        _SCL_SECURE_NO_WARNINGS
    )

    # Same 8 MB stack the test target needs: a NotchController's scorer history
    # is ~512 kB since the FFT went 2048-wide, and MainComponent builds eight.
    target_link_options(HandsFreeSnapshot PRIVATE "/STACK:8388608")
endif()

# PeakinessSweep -- offline peakiness distribution sweep, no window, no device.
#
# Same add_executable / target_sources / target_include_directories /
# MSVC-options STRUCTURE as HandsFreeSnapshot above, but a much smaller
# source list: this tool drives only Detector and PeakinessAnalyzer, not the
# whole app. Reusing HANDSFREE_CORE_SOURCES here would pull in MainComponent,
# SpectrumView, AudioEngine and the rest of the GUI/app layer -- none of which
# this tool touches -- and force-link juce_gui_basics, juce_graphics,
# juce_audio_devices and juce_cryptography for no reason. Detector.cpp and
# PeakinessAnalyzer.cpp compile standalone against juce_dsp and
# LockFreeRingBuffer.h (a header-only template), so that is all that is
# listed and linked.
add_executable(PeakinessSweep
    peakiness_sweep.cpp
)

target_sources(PeakinessSweep PRIVATE
    ${CMAKE_SOURCE_DIR}/src/dsp/Detector.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/Detector.h
    ${CMAKE_SOURCE_DIR}/src/dsp/PeakinessAnalyzer.cpp
    ${CMAKE_SOURCE_DIR}/src/dsp/PeakinessAnalyzer.h
    ${CMAKE_SOURCE_DIR}/src/dsp/LockFreeRingBuffer.h
)

target_include_directories(PeakinessSweep PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)

# Detector uses juce_dsp for its FFT and windowing function; nothing here
# needs a GUI module, an audio device, graphics, fonts or cryptography.
target_link_libraries(PeakinessSweep PRIVATE
    juce::juce_dsp
    juce::juce_recommended_config_flags
)

if(MSVC)
    target_compile_definitions(PeakinessSweep PRIVATE
        _CRT_SECURE_NO_WARNINGS
        _SCL_SECURE_NO_WARNINGS
    )

    # Same stack margin as the other tool target; this one's own call depth
    # is much shallower, but there is no reason to run it any tighter.
    target_link_options(PeakinessSweep PRIVATE "/STACK:8388608")
endif()

# AfcSim -- lane A research (STOPPED 2026-10-19, see
# docs/superpowers/decisions/2026-10-19-lane-a-afc.md). Closed-loop simulation of
# an adaptive feedback canceller that is deliberately NOT part of the app: the
# owner's constraint is "no audible degradation", and PEM-AFC could not be shown
# to meet it. Kept so the work can be resumed from measured numbers.
add_executable(AfcSim
    afc/afcsim.cpp
    afc/AfcCanceller.cpp
    afc/AfcCanceller.h
)
target_include_directories(AfcSim PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/afc)
target_link_libraries(AfcSim PRIVATE juce::juce_dsp juce::juce_recommended_config_flags)

# No URL fetch, no browser: same switches as the app (review 2026-10-20, M10);
# without them a Linux box with no libcurl cannot link any tool.
foreach(tool HandsFreeSnapshot PeakinessSweep AfcSim)
    if(TARGET ${tool})
        target_compile_definitions(${tool} PRIVATE JUCE_WEB_BROWSER=0 JUCE_USE_CURL=0)
    endif()
endforeach()
