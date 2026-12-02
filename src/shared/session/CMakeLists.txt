add_library(vaporview_session_format STATIC
    CalibrationWaves.cpp CalibrationWaves.h
    SessionRecovery.cpp SessionRecovery.h
    ${CMAKE_CURRENT_SOURCE_DIR}/HarmonicWaveform.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/HarmonicWaveform.h
    ${CMAKE_CURRENT_SOURCE_DIR}/FpgaSessionArchive.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/FpgaSessionArchive.h
    ${CMAKE_CURRENT_SOURCE_DIR}/NavigationStatusCsv.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/NavigationStatusCsv.h
    ${CMAKE_CURRENT_SOURCE_DIR}/RecordingOrigin.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/RecordingOrigin.h
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionDeviceConfig.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionDeviceConfig.h
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionManifest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionManifest.h
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionPackageInitializer.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionPackageInitializer.h
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionPackageLayout.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionPackageLayout.h
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionPathResolver.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionPathResolver.h
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionSensorCsv.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/SessionSensorCsv.h
    ${CMAKE_CURRENT_SOURCE_DIR}/UnifiedRawDat.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/UnifiedRawDat.h
)

target_include_directories(vaporview_session_format PUBLIC
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(vaporview_session_format PUBLIC
    vaporview_protocol
    Qt6::Core
)
