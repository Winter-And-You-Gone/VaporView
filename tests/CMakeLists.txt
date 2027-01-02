set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
if(WIN32)
    add_executable(vaporview_test_desktop windows_test_desktop.cpp)
    target_link_libraries(vaporview_test_desktop PRIVATE user32)
endif()
# Every Windows test (including child processes) runs on an isolated native desktop.
# Keep this at registration level so plain ctest is as safe as the build scripts.
function(vaporview_add_test)
    cmake_parse_arguments(PARSE_ARGV 0 test "" "NAME" "COMMAND")
    list(POP_FRONT test_COMMAND executable)
    if(TARGET "${executable}")
        set(build_target "${executable}")
        set(executable "$<TARGET_FILE:${executable}>")
        if(WIN32)
            add_dependencies(${build_target} vaporview_test_desktop)
        endif()
    endif()
    if(WIN32)
        add_test(NAME ${test_NAME} COMMAND vaporview_test_desktop ${executable} ${test_COMMAND})
    else()
        add_test(NAME ${test_NAME} COMMAND ${executable} ${test_COMMAND})
    endif()
    set_property(TEST ${test_NAME} PROPERTY VAPORVIEW_BUILD_TARGET "${build_target}")
endfunction()

add_executable(ui_stall_tracer_test ui_stall_tracer_test.cpp)
target_link_libraries(ui_stall_tracer_test PRIVATE vaporview_app_config Qt6::Core)
vaporview_add_test(NAME ui_stall_tracer_test COMMAND ui_stall_tracer_test)
set_tests_properties(ui_stall_tracer_test PROPERTIES LABELS "fast;unit;diagnostics" TIMEOUT 30)

add_executable(sdfm300_protocol_test sdfm300_protocol_test.cpp)
target_include_directories(sdfm300_protocol_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(sdfm300_protocol_test PRIVATE vaporview_sky_core vaporview_session_format)
vaporview_add_test(NAME sdfm300_protocol_test COMMAND sdfm300_protocol_test)
set_tests_properties(sdfm300_protocol_test PROPERTIES LABELS "fast;unit;protocol" TIMEOUT 30)


add_executable(log_context_test log_context_test.cpp)
add_executable(sky_console_diagnostics_test sky_console_diagnostics_test.cpp)
target_include_directories(sky_console_diagnostics_test PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(sky_console_diagnostics_test PRIVATE Qt6::Core)
vaporview_add_test(NAME sky_console_diagnostics_test COMMAND sky_console_diagnostics_test)
set_tests_properties(sky_console_diagnostics_test PROPERTIES LABELS "fast;unit;logging" TIMEOUT 30)
target_include_directories(log_context_test PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(log_context_test PRIVATE vaporview_sky_core Qt6::Core)
vaporview_add_test(NAME log_context_test COMMAND log_context_test)
set_tests_properties(log_context_test PROPERTIES LABELS "fast;unit;logging" TIMEOUT 30)

if(WIN32)
    add_executable(wer_crash_helper wer_crash_helper.cpp)
    vaporview_add_test(NAME wer_crash_helper_safe_test COMMAND powershell.exe -NoProfile -ExecutionPolicy Bypass
        -File ${CMAKE_SOURCE_DIR}/scripts/diagnostics/test-wer-crash-helper.ps1 -Helper $<TARGET_FILE:wer_crash_helper>)
    set_tests_properties(wer_crash_helper_safe_test PROPERTIES LABELS "fast;unit;diagnostics" TIMEOUT 30)
endif()

add_executable(epsilon_raw_satellite_test epsilon_raw_satellite_test.cpp)
target_link_libraries(epsilon_raw_satellite_test PRIVATE vaporview_ppk_observation)
vaporview_add_test(NAME epsilon_raw_satellite_test COMMAND epsilon_raw_satellite_test)
set_tests_properties(epsilon_raw_satellite_test PROPERTIES LABELS "fast;unit;ppk")
add_executable(ppk_pipeline_test ppk_pipeline_test.cpp)
target_compile_definitions(ppk_pipeline_test PRIVATE VAPORVIEW_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(ppk_pipeline_test PRIVATE vaporview_ppk vaporview_sky_core vaporview_ground_session_core)
vaporview_add_test(NAME ppk_pipeline_test COMMAND ppk_pipeline_test)
set_tests_properties(ppk_pipeline_test PROPERTIES LABELS "integration;ppk" TIMEOUT 180)
add_executable(session_ppk_ui_test session_ppk_ui_test.cpp)
target_compile_definitions(session_ppk_ui_test PRIVATE VAPORVIEW_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(session_ppk_ui_test PRIVATE vaporview_ground_session_ui vaporview_app_theme vaporview_ground_main_support Qt6::Widgets)
vaporview_add_test(NAME session_ppk_ui_test COMMAND session_ppk_ui_test)
set_tests_properties(session_ppk_ui_test PROPERTIES LABELS "integration;ppk;ui" TIMEOUT 60 RUN_SERIAL TRUE)
foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set(CMAKE_RUNTIME_OUTPUT_DIRECTORY_${config} "${CMAKE_BINARY_DIR}")
endforeach()

add_executable(trajectory_buffer_test
    ${CMAKE_CURRENT_SOURCE_DIR}/trajectory_buffer_test.cpp
)
target_link_libraries(trajectory_buffer_test PRIVATE vaporview_geo_core)
vaporview_add_test(NAME trajectory_buffer_test COMMAND trajectory_buffer_test)

add_executable(trajectory_quality_test
    ${CMAKE_CURRENT_SOURCE_DIR}/trajectory_quality_test.cpp
)
target_link_libraries(trajectory_quality_test PRIVATE vaporview_geo_core)
vaporview_add_test(NAME trajectory_quality_test COMMAND trajectory_quality_test)


add_executable(trajectory_heatmap_test
    ${CMAKE_CURRENT_SOURCE_DIR}/trajectory_heatmap_test.cpp
)
target_link_libraries(trajectory_heatmap_test PRIVATE vaporview_geo_core)
vaporview_add_test(NAME trajectory_heatmap_test COMMAND trajectory_heatmap_test)

add_executable(trajectory_replay_test
    ${CMAKE_CURRENT_SOURCE_DIR}/trajectory_replay_test.cpp
)
target_link_libraries(trajectory_replay_test PRIVATE vaporview_geo_core)
vaporview_add_test(NAME trajectory_replay_test COMMAND trajectory_replay_test)

add_executable(session_track_reader_test
    ${CMAKE_CURRENT_SOURCE_DIR}/session_track_reader_test.cpp
)
target_link_libraries(session_track_reader_test PRIVATE vaporview_geo_core)
vaporview_add_test(NAME session_track_reader_test COMMAND session_track_reader_test)

add_executable(coordinate_transform_test
    ${CMAKE_CURRENT_SOURCE_DIR}/coordinate_transform_test.cpp
)
target_link_libraries(coordinate_transform_test PRIVATE vaporview_geo_core)
vaporview_add_test(NAME coordinate_transform_test COMMAND coordinate_transform_test)

add_executable(height_reference_test
    ${CMAKE_CURRENT_SOURCE_DIR}/height_reference_test.cpp
)
target_link_libraries(height_reference_test PRIVATE vaporview_geo_core)
vaporview_add_test(NAME height_reference_test COMMAND height_reference_test)

add_executable(map_data_script_test
    ${CMAKE_CURRENT_SOURCE_DIR}/map_data_script_test.cpp
)
target_compile_definitions(map_data_script_test PRIVATE
    VAPORVIEW_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
)
target_link_libraries(map_data_script_test PRIVATE Qt6::Core)
vaporview_add_test(NAME map_data_script_test COMMAND map_data_script_test)
set_tests_properties(map_data_script_test PROPERTIES
    SKIP_RETURN_CODE 77
)

find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND)
    vaporview_add_test(NAME logging_language_audit_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/scripts/audit_logging_language.py
                --root ${CMAKE_SOURCE_DIR}
                --self-test
    )
    vaporview_add_test(NAME logging_event_catalog_audit_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/scripts/audit_logging_events.py
                --root ${CMAKE_SOURCE_DIR}
                --self-test
    )
    vaporview_add_test(NAME logging_legacy_audit_test
        COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_SOURCE_DIR}/scripts/audit_legacy_logging.py
                --root ${CMAKE_SOURCE_DIR}
                --self-test
    )
    set_tests_properties(logging_language_audit_test PROPERTIES
        TIMEOUT 30
        LABELS "fast;unit;logging"
    )
    set_tests_properties(logging_event_catalog_audit_test PROPERTIES
        TIMEOUT 30
        LABELS "fast;unit;logging"
    )
    set_tests_properties(logging_legacy_audit_test PROPERTIES
        TIMEOUT 30
        LABELS "fast;unit;logging"
    )
endif()

add_executable(ui_log_model_test
    ${CMAKE_CURRENT_SOURCE_DIR}/ui_log_model_test.cpp
)
target_include_directories(ui_log_model_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(ui_log_model_test PRIVATE vaporview_main_window)
vaporview_add_test(NAME ui_log_model_test COMMAND ui_log_model_test)

add_executable(single_level_popup_menu_test
    ${CMAKE_CURRENT_SOURCE_DIR}/single_level_popup_menu_test.cpp
)
target_include_directories(single_level_popup_menu_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(single_level_popup_menu_test PRIVATE vaporview_app_theme)
vaporview_add_test(NAME single_level_popup_menu_test COMMAND single_level_popup_menu_test)
add_executable(button_focus_style_test button_focus_style_test.cpp)
target_link_libraries(button_focus_style_test PRIVATE vaporview_app_theme)
vaporview_add_test(NAME button_focus_style_test COMMAND button_focus_style_test)
set_tests_properties(button_focus_style_test PROPERTIES TIMEOUT 30 LABELS "fast;ui;accessibility" RUN_SERIAL TRUE)
add_executable(windows_menu_font_test windows_menu_font_test.cpp)
target_link_libraries(windows_menu_font_test PRIVATE vaporview_app_theme)
vaporview_add_test(NAME windows_menu_font_test COMMAND windows_menu_font_test)
set_tests_properties(windows_menu_font_test PROPERTIES TIMEOUT 45 LABELS "ui;theme" RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
set_tests_properties(ui_log_model_test PROPERTIES
    TIMEOUT 30
    LABELS "fast;unit;logging;ui"
)

add_executable(main_window_log_panel_test
    ${CMAKE_CURRENT_SOURCE_DIR}/main_window_log_panel_test.cpp
)
target_include_directories(main_window_log_panel_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_compile_definitions(main_window_log_panel_test PRIVATE
    VAPORVIEW_MAIN_WINDOW_TESTING=1
)
target_link_libraries(main_window_log_panel_test PRIVATE
    vaporview_main_window
    Qt6::Widgets
)
add_dependencies(main_window_log_panel_test VaporViewRuntimeResources)
vaporview_add_test(NAME main_window_log_panel_test COMMAND main_window_log_panel_test)
set_tests_properties(main_window_log_panel_test PROPERTIES
    TIMEOUT 60
    LABELS "fast;integration;logging;ui;main-window"
)

add_executable(tcp_wave_encoding_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tcp_wave_encoding_test.cpp
)
target_include_directories(tcp_wave_encoding_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(tcp_wave_encoding_test PRIVATE vaporview_sky_core)
vaporview_add_test(NAME tcp_wave_encoding_test COMMAND tcp_wave_encoding_test)

add_executable(water_profile_accumulator_test water_profile_accumulator_test.cpp)
target_link_libraries(water_profile_accumulator_test PRIVATE vaporview_ground_wave)
vaporview_add_test(NAME water_profile_accumulator_test COMMAND water_profile_accumulator_test)
set_tests_properties(water_profile_accumulator_test PROPERTIES LABELS "fast;unit;tcp-wave")

add_executable(tcp_wave_panel_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tcp_wave_panel_test.cpp
)
target_include_directories(tcp_wave_panel_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_compile_definitions(tcp_wave_panel_test PRIVATE
    VAPORVIEW_MAIN_WINDOW_TESTING=1
)
target_link_libraries(tcp_wave_panel_test PRIVATE vaporview_ground_wave vaporview_ground_device_core Qt6::Network)
add_dependencies(tcp_wave_panel_test VaporViewRuntimeResources)
vaporview_add_test(NAME tcp_wave_panel_test COMMAND tcp_wave_panel_test)

add_executable(temperature_controller_protocol_test
    ${CMAKE_CURRENT_SOURCE_DIR}/temperature_controller_protocol_test.cpp
)
target_include_directories(temperature_controller_protocol_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(temperature_controller_protocol_test PRIVATE vaporview_sky_core)
vaporview_add_test(NAME temperature_controller_protocol_test COMMAND temperature_controller_protocol_test)

add_executable(hc2a_protocol_test hc2a_protocol_test.cpp)
target_include_directories(hc2a_protocol_test PRIVATE ${CMAKE_SOURCE_DIR}/include)
vaporview_add_test(NAME hc2a_protocol_test COMMAND hc2a_protocol_test)
set_tests_properties(hc2a_protocol_test PROPERTIES LABELS "fast;unit;protocol" TIMEOUT 30)

add_executable(serial_baud_rate_test
    ${CMAKE_CURRENT_SOURCE_DIR}/serial_baud_rate_test.cpp
)
target_include_directories(serial_baud_rate_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(serial_baud_rate_test PRIVATE Qt6::Widgets vaporview_protocol)
vaporview_add_test(NAME serial_baud_rate_test COMMAND serial_baud_rate_test)
set_tests_properties(serial_baud_rate_test PROPERTIES
    TIMEOUT 30
    LABELS "fast;unit;ui;serial"
)

add_executable(ai8_temperature_controller_protocol_test
    ${CMAKE_CURRENT_SOURCE_DIR}/ai8_temperature_controller_protocol_test.cpp
)
target_include_directories(ai8_temperature_controller_protocol_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(ai8_temperature_controller_protocol_test PRIVATE vaporview_sky_core)
vaporview_add_test(NAME ai8_temperature_controller_protocol_test COMMAND ai8_temperature_controller_protocol_test)

add_executable(ai8_temperature_controller_collector_test
    ${CMAKE_CURRENT_SOURCE_DIR}/ai8_temperature_controller_collector_test.cpp
)
target_include_directories(ai8_temperature_controller_collector_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(ai8_temperature_controller_collector_test PRIVATE vaporview_sky_core)
vaporview_add_test(NAME ai8_temperature_controller_collector_test COMMAND ai8_temperature_controller_collector_test)

add_executable(ai8_temperature_controller_panel_test
    ${CMAKE_CURRENT_SOURCE_DIR}/ai8_temperature_controller_panel_test.cpp
)
target_include_directories(ai8_temperature_controller_panel_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(ai8_temperature_controller_panel_test PRIVATE
    vaporview_ground_widgets
    vaporview_sky_core
)
add_dependencies(ai8_temperature_controller_panel_test VaporViewRuntimeResources)
vaporview_add_test(NAME ai8_temperature_controller_panel_test COMMAND ai8_temperature_controller_panel_test)
vaporview_add_test(NAME ai8_auto_apply_test COMMAND ai8_temperature_controller_panel_test --auto-apply-only)

add_executable(ai8_device_session_test
    ${CMAKE_CURRENT_SOURCE_DIR}/ai8_device_session_test.cpp
)
target_include_directories(ai8_device_session_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(ai8_device_session_test PRIVATE
    vaporview_ground_device_core
    Qt6::Network
)
vaporview_add_test(NAME ai8_device_session_test COMMAND ai8_device_session_test)

add_executable(epsilon_settings_test
    ${CMAKE_CURRENT_SOURCE_DIR}/epsilon_settings_test.cpp
)
target_link_libraries(epsilon_settings_test PRIVATE vaporview_protocol)
vaporview_add_test(NAME epsilon_settings_test COMMAND epsilon_settings_test)
set_tests_properties(epsilon_settings_test PROPERTIES LABELS "fast;epsilon")

add_executable(epsilon_device_session_test
    ${CMAKE_CURRENT_SOURCE_DIR}/epsilon_device_session_test.cpp
)
target_include_directories(epsilon_device_session_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(epsilon_device_session_test PRIVATE
    vaporview_ground_device_core
    Qt6::Network
)
vaporview_add_test(NAME epsilon_device_session_test COMMAND epsilon_device_session_test)

add_executable(rd105_device_session_test
    ${CMAKE_CURRENT_SOURCE_DIR}/rd105_device_session_test.cpp
)
target_include_directories(rd105_device_session_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(rd105_device_session_test PRIVATE
    vaporview_ground_device_core
    Qt6::Network
)
vaporview_add_test(NAME rd105_device_session_test COMMAND rd105_device_session_test)

add_executable(temperature_controller_panel_test
    ${CMAKE_CURRENT_SOURCE_DIR}/temperature_controller_panel_test.cpp
)
target_include_directories(temperature_controller_panel_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(temperature_controller_panel_test PRIVATE
    vaporview_ground_widgets
    vaporview_sky_core
)
add_dependencies(temperature_controller_panel_test VaporViewRuntimeResources)
vaporview_add_test(NAME temperature_controller_panel_test COMMAND temperature_controller_panel_test)
vaporview_add_test(NAME temperature_trend_axis_test COMMAND temperature_controller_panel_test --chart-axis)

add_executable(telemetry_codec_test
    ${CMAKE_CURRENT_SOURCE_DIR}/telemetry_codec_test.cpp
)
target_include_directories(telemetry_codec_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(telemetry_codec_test PRIVATE vaporview_protocol)
vaporview_add_test(NAME telemetry_codec_test COMMAND telemetry_codec_test)

add_executable(fpga_vlp1_test
    ${CMAKE_CURRENT_SOURCE_DIR}/fpga_vlp1_test.cpp
)
target_include_directories(fpga_vlp1_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(fpga_vlp1_test PRIVATE vaporview_protocol)
vaporview_add_test(NAME fpga_vlp1_test COMMAND fpga_vlp1_test)
set_tests_properties(fpga_vlp1_test PROPERTIES LABELS "fast;unit;fpga")

add_executable(fpga_waveform_assembler_test
    ${CMAKE_CURRENT_SOURCE_DIR}/fpga_waveform_assembler_test.cpp
)
target_include_directories(fpga_waveform_assembler_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(fpga_waveform_assembler_test PRIVATE vaporview_protocol)
vaporview_add_test(NAME fpga_waveform_assembler_test COMMAND fpga_waveform_assembler_test)
set_tests_properties(fpga_waveform_assembler_test PROPERTIES LABELS "fast;unit;fpga")

add_executable(fpga_sensor_decoder_test
    ${CMAKE_CURRENT_SOURCE_DIR}/fpga_sensor_decoder_test.cpp
)
target_include_directories(fpga_sensor_decoder_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(fpga_sensor_decoder_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME fpga_sensor_decoder_test COMMAND fpga_sensor_decoder_test)
set_tests_properties(fpga_sensor_decoder_test PROPERTIES LABELS "fast;unit;fpga")

add_executable(fpga_virtual_tcp_transport_test fpga_virtual_tcp_transport_test.cpp)
target_link_libraries(fpga_virtual_tcp_transport_test PRIVATE vaporview_fpga_device_core)
vaporview_add_test(NAME fpga_virtual_tcp_transport_test COMMAND fpga_virtual_tcp_transport_test)
set_tests_properties(fpga_virtual_tcp_transport_test PROPERTIES LABELS "fast;integration;fpga" TIMEOUT 20)

add_executable(fpga_device_session_test
    ${CMAKE_CURRENT_SOURCE_DIR}/fpga_device_session_test.cpp
)
target_include_directories(fpga_device_session_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(fpga_device_session_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME fpga_device_session_test COMMAND fpga_device_session_test)
set_tests_properties(fpga_device_session_test PROPERTIES LABELS "fast;unit;fpga")

foreach(fpga_test sensor_adapter usb_transport controller)
    add_executable(fpga_${fpga_test}_test ${CMAKE_CURRENT_SOURCE_DIR}/fpga_${fpga_test}_test.cpp)
    target_link_libraries(fpga_${fpga_test}_test PRIVATE vaporview_ground_device_core)
    vaporview_add_test(NAME fpga_${fpga_test}_test COMMAND fpga_${fpga_test}_test)
    set_tests_properties(fpga_${fpga_test}_test PROPERTIES LABELS "fast;unit;fpga" TIMEOUT 60)
endforeach()

vaporview_add_test(NAME fpga_selective_connection_test COMMAND fpga_controller_test --selective-connection)
set_tests_properties(fpga_selective_connection_test PROPERTIES LABELS "fast;unit;fpga" TIMEOUT 30)

vaporview_add_test(NAME fpga_sensor_configuration_test COMMAND fpga_controller_test --sensor-config)
set_tests_properties(fpga_sensor_configuration_test PROPERTIES LABELS "integration;fpga" TIMEOUT 60)
vaporview_add_test(NAME fpga_startup_warning_grace_test COMMAND fpga_controller_test --startup-grace)
set_tests_properties(fpga_startup_warning_grace_test PROPERTIES LABELS "integration;fpga" TIMEOUT 60)

add_executable(fpga_telemetry_test ${CMAKE_CURRENT_SOURCE_DIR}/fpga_telemetry_test.cpp)
add_executable(fpga_extensions_test ${CMAKE_CURRENT_SOURCE_DIR}/fpga_extensions_test.cpp)
target_link_libraries(fpga_extensions_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME fpga_extensions_test COMMAND fpga_extensions_test)
set_tests_properties(fpga_extensions_test PROPERTIES LABELS "integration;fpga" TIMEOUT 120)

add_executable(fpga_uart_exchange_test ${CMAKE_CURRENT_SOURCE_DIR}/fpga_uart_exchange_test.cpp)
target_link_libraries(fpga_uart_exchange_test PRIVATE vaporview_fpga_device_core)
vaporview_add_test(NAME fpga_uart_exchange_test COMMAND fpga_uart_exchange_test)
set_tests_properties(fpga_uart_exchange_test PROPERTIES LABELS "integration;fpga" TIMEOUT 60)

add_executable(tec103_gpio_protocol_test ${CMAKE_CURRENT_SOURCE_DIR}/tec103_gpio_protocol_test.cpp)
target_link_libraries(tec103_gpio_protocol_test PRIVATE vaporview_fpga_device_core)
vaporview_add_test(NAME tec103_gpio_protocol_test COMMAND tec103_gpio_protocol_test)
set_tests_properties(tec103_gpio_protocol_test PROPERTIES LABELS "fast;unit;fpga")

add_executable(tec103_gpio_controller_test ${CMAKE_CURRENT_SOURCE_DIR}/tec103_gpio_controller_test.cpp)
target_link_libraries(tec103_gpio_controller_test PRIVATE vaporview_fpga_device_core)
vaporview_add_test(NAME tec103_gpio_controller_test COMMAND tec103_gpio_controller_test)
set_tests_properties(tec103_gpio_controller_test PROPERTIES LABELS "integration;fpga" TIMEOUT 60)
target_link_libraries(fpga_telemetry_test PRIVATE vaporview_fpga_device_core)
vaporview_add_test(NAME fpga_telemetry_test COMMAND fpga_telemetry_test)
set_tests_properties(fpga_telemetry_test PROPERTIES LABELS "fast;unit;fpga" TIMEOUT 60)

add_executable(fpga_simulator_test fpga_simulator_test.cpp)
target_link_libraries(fpga_simulator_test PRIVATE vaporview_ground_device_core vaporview_water_calibration_core)
add_dependencies(fpga_simulator_test VaporViewFpgaSimulator VaporViewSkyCore)
vaporview_add_test(NAME fpga_simulator_test COMMAND fpga_simulator_test)
vaporview_add_test(NAME fpga_simulator_e2e_test COMMAND fpga_simulator_test --process)
set_tests_properties(fpga_simulator_test fpga_simulator_e2e_test PROPERTIES LABELS "integration;fpga" TIMEOUT 90)

add_executable(fpga_serial_budget_test ${CMAKE_CURRENT_SOURCE_DIR}/fpga_serial_budget_test.cpp)
target_link_libraries(fpga_serial_budget_test PRIVATE vaporview_fpga_device_core)
vaporview_add_test(NAME fpga_serial_budget_test COMMAND fpga_serial_budget_test)
set_tests_properties(fpga_serial_budget_test PROPERTIES LABELS "fast;unit;fpga" TIMEOUT 60)

add_executable(fpga_remote_controller_test ${CMAKE_CURRENT_SOURCE_DIR}/fpga_remote_controller_test.cpp)
target_link_libraries(fpga_remote_controller_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME fpga_remote_controller_test COMMAND fpga_remote_controller_test)
set_tests_properties(fpga_remote_controller_test PROPERTIES LABELS "unit;fpga" TIMEOUT 120)

foreach(sky_fpga_test backend runtime recording)
    add_executable(sky_fpga_${sky_fpga_test}_test ${CMAKE_CURRENT_SOURCE_DIR}/sky_fpga_${sky_fpga_test}_test.cpp)
    target_link_libraries(sky_fpga_${sky_fpga_test}_test PRIVATE vaporview_sky_core)
    vaporview_add_test(NAME sky_fpga_${sky_fpga_test}_test COMMAND sky_fpga_${sky_fpga_test}_test)
    set_tests_properties(sky_fpga_${sky_fpga_test}_test PROPERTIES LABELS "fast;unit;fpga;sky" TIMEOUT 90)
endforeach()

vaporview_add_test(NAME sky_fpga_epsilon_test COMMAND sky_fpga_runtime_test --epsilon-mailbox)
set_tests_properties(sky_fpga_epsilon_test PROPERTIES LABELS "integration;fpga;sky;epsilon" TIMEOUT 240)
vaporview_add_test(NAME sky_fpga_usb_discovery_test COMMAND sky_fpga_runtime_test --discovery-only)
set_tests_properties(sky_fpga_usb_discovery_test PROPERTIES LABELS "fast;unit;fpga;sky" TIMEOUT 30)
vaporview_add_test(NAME sky_fpga_storage_failure_context_test COMMAND sky_fpga_runtime_test --storage-failure-context)
set_tests_properties(sky_fpga_storage_failure_context_test PROPERTIES LABELS "integration;fpga;sky;logging" TIMEOUT 90)
vaporview_add_test(NAME sky_fpga_ai8_fault_status_test COMMAND sky_fpga_runtime_test --ai8-fault-status)
set_tests_properties(sky_fpga_ai8_fault_status_test PROPERTIES LABELS "integration;fpga;sky" TIMEOUT 60)

add_executable(fpga_session_archive_test ${CMAKE_CURRENT_SOURCE_DIR}/fpga_session_archive_test.cpp)
target_link_libraries(fpga_session_archive_test PRIVATE vaporview_ground_session_core)
vaporview_add_test(NAME fpga_session_archive_test COMMAND fpga_session_archive_test)
set_tests_properties(fpga_session_archive_test PROPERTIES LABELS "fast;unit;fpga" TIMEOUT 60)

target_link_libraries(sky_fpga_recording_test PRIVATE vaporview_ground_session_core)
vaporview_add_test(NAME fpga_adc_recording_test COMMAND sky_fpga_recording_test --adc)
set_tests_properties(fpga_adc_recording_test PROPERTIES LABELS "fast;fpga;session;calibration" TIMEOUT 60)

add_executable(fpga_control_page_test ${CMAKE_CURRENT_SOURCE_DIR}/fpga_control_page_test.cpp)
target_link_libraries(fpga_control_page_test PRIVATE vaporview_ground_widgets vaporview_app_config)
add_dependencies(fpga_control_page_test VaporViewRuntimeResources)
vaporview_add_test(NAME fpga_control_page_test COMMAND fpga_control_page_test)
set_tests_properties(fpga_control_page_test PROPERTIES LABELS "gui;fpga" TIMEOUT 60 RUN_SERIAL TRUE)

add_executable(fpga_main_window_test ${CMAKE_CURRENT_SOURCE_DIR}/fpga_main_window_test.cpp)
add_executable(remote_connection_workflow_test remote_connection_workflow_test.cpp)
target_compile_definitions(remote_connection_workflow_test PRIVATE VAPORVIEW_MAIN_WINDOW_TESTING=1)
target_link_libraries(remote_connection_workflow_test PRIVATE vaporview_main_window vaporview_ground_device_core)
add_dependencies(remote_connection_workflow_test VaporViewRuntimeResources)
add_dependencies(remote_connection_workflow_test VaporViewSkyCore)
if(COMMAND vaporview_stage_osgearth_runtime)
    vaporview_stage_osgearth_runtime(remote_connection_workflow_test)
endif()
vaporview_add_test(NAME remote_connection_workflow_test COMMAND remote_connection_workflow_test)
if(WIN32)
    vaporview_add_test(NAME developer_remote_simulation_test COMMAND remote_connection_workflow_test --developer-simulation-only)
endif()
vaporview_add_test(NAME remote_wave_page_cadence_test COMMAND remote_connection_workflow_test --wave-page-cadence)
set_tests_properties(remote_wave_page_cadence_test PROPERTIES LABELS "gui;fpga;integration;sky" TIMEOUT 60 RUN_SERIAL TRUE)
vaporview_add_test(NAME sky_simulated_transport_switch_test COMMAND remote_connection_workflow_test --simulation-switch-only)
set_tests_properties(sky_simulated_transport_switch_test PROPERTIES LABELS "gui;fpga;integration;sky" TIMEOUT 60 RUN_SERIAL TRUE)
if(Python3_Interpreter_FOUND)
    vaporview_add_test(NAME gateway_recording_workflow_test COMMAND remote_connection_workflow_test
        --gateway "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/gateway_recording_workflow.py")
    set_tests_properties(gateway_recording_workflow_test PROPERTIES LABELS "gui;gateway;integration" TIMEOUT 120 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
endif()
vaporview_add_test(NAME gateway_browser_workflow_test COMMAND remote_connection_workflow_test
    --gateway-browser "${CMAKE_CURRENT_SOURCE_DIR}/gateway_browser_workflow.cjs")
set_tests_properties(gateway_browser_workflow_test PROPERTIES LABELS "gui;gateway;integration" TIMEOUT 120 RUN_SERIAL TRUE SKIP_RETURN_CODE 77)
vaporview_add_test(NAME remote_title_actions_test COMMAND remote_connection_workflow_test --title-actions-only)
vaporview_add_test(NAME remote_config_late_result_test COMMAND remote_connection_workflow_test --config-late-result)
vaporview_add_test(NAME remote_wave_config_timeout_test COMMAND remote_connection_workflow_test --wave-config-timeout)
vaporview_add_test(NAME remote_config_read_timeout_test COMMAND remote_connection_workflow_test --config-read-timeout)
vaporview_add_test(NAME remote_config_invalid_result_test COMMAND remote_connection_workflow_test --config-invalid-result)
vaporview_add_test(NAME remote_config_legacy_read_retry_test COMMAND remote_connection_workflow_test --config-legacy-read-retry)
vaporview_add_test(NAME remote_config_contextual_read_retry_test COMMAND remote_connection_workflow_test --config-contextual-read-retry)
vaporview_add_test(NAME remote_config_legacy_apply_retry_test COMMAND remote_connection_workflow_test --config-legacy-apply-retry)
set_tests_properties(remote_config_legacy_read_retry_test remote_config_contextual_read_retry_test remote_config_legacy_apply_retry_test
    PROPERTIES LABELS "gui;integration;sky" TIMEOUT 60 RUN_SERIAL TRUE)
set_tests_properties(remote_config_late_result_test remote_wave_config_timeout_test
    PROPERTIES LABELS "gui;integration;sky" TIMEOUT 70 RUN_SERIAL TRUE)
set_tests_properties(remote_config_read_timeout_test
    PROPERTIES LABELS "gui;integration;sky" TIMEOUT 100 RUN_SERIAL TRUE)
set_tests_properties(remote_config_invalid_result_test
    PROPERTIES LABELS "gui;integration;sky" TIMEOUT 30 RUN_SERIAL TRUE)
set_tests_properties(remote_title_actions_test PROPERTIES LABELS "gui;fpga;integration" TIMEOUT 90 RUN_SERIAL TRUE)
set_tests_properties(remote_connection_workflow_test PROPERTIES LABELS "gui;fpga;integration;performance" TIMEOUT 90 RUN_SERIAL TRUE)
target_compile_definitions(fpga_main_window_test PRIVATE VAPORVIEW_MAIN_WINDOW_TESTING=1)
target_link_libraries(fpga_main_window_test PRIVATE vaporview_main_window vaporview_ground_device_core)
add_dependencies(fpga_main_window_test VaporViewRuntimeResources)
if(COMMAND vaporview_stage_osgearth_runtime)
    vaporview_stage_osgearth_runtime(fpga_main_window_test)
endif()
vaporview_add_test(NAME fpga_main_window_test COMMAND fpga_main_window_test --window-layout-only)
set_tests_properties(fpga_main_window_test PROPERTIES LABELS "gui;fpga" TIMEOUT 120 RUN_SERIAL TRUE)
vaporview_add_test(NAME tec103_pid_layout_test COMMAND fpga_main_window_test --tec103-pid-layout)
set_tests_properties(tec103_pid_layout_test PROPERTIES LABELS "gui;fpga;layout" TIMEOUT 60 RUN_SERIAL TRUE)
# Keep every existing scenario, with the same per-test deadline, without making
# the window/layout case accumulate all of their asynchronous waits.
vaporview_add_test(NAME fpga_relay_configuration_test COMMAND fpga_main_window_test --relay-configuration)
vaporview_add_test(NAME fpga_epsilon_packets_test COMMAND fpga_main_window_test --epsilon-packets)
set_tests_properties(fpga_epsilon_packets_test PROPERTIES LABELS "gui;fpga;epsilon" TIMEOUT 120 RUN_SERIAL TRUE)
vaporview_add_test(NAME fpga_remote_page_routing_test COMMAND fpga_main_window_test --remote-page-routing)
vaporview_add_test(NAME fpga_remote_home_actions_test COMMAND fpga_main_window_test --remote-home-actions)
vaporview_add_test(NAME fpga_remote_ai8_fault_status_test COMMAND fpga_main_window_test --ai8-fault-status)
vaporview_add_test(NAME fpga_transport_capabilities_test COMMAND fpga_main_window_test --transport-capabilities)
set_tests_properties(fpga_relay_configuration_test fpga_remote_page_routing_test
    fpga_remote_home_actions_test fpga_remote_ai8_fault_status_test fpga_transport_capabilities_test PROPERTIES LABELS "gui;fpga" TIMEOUT 120 RUN_SERIAL TRUE)
vaporview_add_test(NAME fpga_config_action_readback_test COMMAND fpga_main_window_test --configuration-action-readback)
set_tests_properties(fpga_config_action_readback_test PROPERTIES LABELS "gui;fpga;integration" TIMEOUT 90 RUN_SERIAL TRUE)
vaporview_add_test(NAME fpga_rtcm_context_test COMMAND fpga_main_window_test --rtcm-context)
set_tests_properties(fpga_rtcm_context_test PROPERTIES LABELS "gui;fpga;logging" TIMEOUT 60 RUN_SERIAL TRUE)
vaporview_add_test(NAME fpga_local_simulator_test COMMAND fpga_main_window_test --local-simulator)
set_tests_properties(fpga_local_simulator_test PROPERTIES LABELS "gui;fpga;integration" TIMEOUT 90 RUN_SERIAL TRUE)
vaporview_add_test(NAME fpga_refresh_budget_test COMMAND fpga_main_window_test --refresh-budget)
set_tests_properties(fpga_refresh_budget_test PROPERTIES LABELS "gui;fpga;performance" TIMEOUT 60 RUN_SERIAL TRUE)
vaporview_add_test(NAME fpga_harmonic_recording_ui_test COMMAND fpga_main_window_test --harmonic-recording)
set_tests_properties(fpga_harmonic_recording_ui_test PROPERTIES LABELS "gui;fpga;integration" TIMEOUT 60 RUN_SERIAL TRUE)
vaporview_add_test(NAME fpga_harmonic_home_test COMMAND fpga_main_window_test --harmonic-home)
set_tests_properties(fpga_harmonic_home_test PROPERTIES LABELS "gui;fpga;layout" TIMEOUT 60 RUN_SERIAL TRUE)
vaporview_add_test(NAME fpga_sensor_draft_ui_test COMMAND fpga_main_window_test --monitor-ui-actions)
set_tests_properties(fpga_sensor_draft_ui_test PROPERTIES LABELS "gui;fpga" TIMEOUT 90 RUN_SERIAL TRUE)
vaporview_add_test(NAME internal_environment_direct_ui_test COMMAND fpga_main_window_test --internal-direct)
set_tests_properties(internal_environment_direct_ui_test PROPERTIES LABELS "gui;integration;internal-environment" TIMEOUT 90)
add_executable(internal_environment_serial_test ${CMAKE_CURRENT_SOURCE_DIR}/internal_environment_serial_test.cpp)
target_link_libraries(internal_environment_serial_test PRIVATE vaporview_fpga_device_core)
vaporview_add_test(NAME internal_environment_serial_test COMMAND internal_environment_serial_test)
set_tests_properties(internal_environment_serial_test PROPERTIES LABELS "fast;unit;internal-environment" TIMEOUT 30)

add_executable(log_service_test
    ${CMAKE_CURRENT_SOURCE_DIR}/log_service_test.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/log_location_other.cpp
)
target_include_directories(log_service_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src/shared
)
target_link_libraries(log_service_test PRIVATE
    vaporview_logging
    vaporview_protocol
    Qt6::Core
)
vaporview_add_test(NAME log_service_test COMMAND log_service_test)
set_tests_properties(log_service_test PROPERTIES TIMEOUT 90)

add_executable(lifecycle_breadcrumb_test
    ${CMAKE_CURRENT_SOURCE_DIR}/lifecycle_breadcrumb_test.cpp
    ${CMAKE_SOURCE_DIR}/src/app/LifecycleBreadcrumb.cpp
)
target_compile_definitions(lifecycle_breadcrumb_test PRIVATE
    VAPORVIEW_LIFECYCLE_BREADCRUMB_TESTING=1
)
target_include_directories(lifecycle_breadcrumb_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(lifecycle_breadcrumb_test PRIVATE Qt6::Core)
vaporview_add_test(NAME lifecycle_breadcrumb_test COMMAND lifecycle_breadcrumb_test)
set_tests_properties(lifecycle_breadcrumb_test PROPERTIES
    TIMEOUT 30
    LABELS "fast;unit;logging"
)
add_executable(log_fatal_helper
    ${CMAKE_CURRENT_SOURCE_DIR}/log_fatal_helper.cpp
)
target_include_directories(log_fatal_helper PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(log_fatal_helper PRIVATE
    vaporview_logging
    Qt6::Core
)
add_dependencies(log_service_test log_fatal_helper)

add_executable(telemetry_tcp_link_test
    ${CMAKE_CURRENT_SOURCE_DIR}/telemetry_tcp_link_test.cpp
)
target_include_directories(telemetry_tcp_link_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(telemetry_tcp_link_test PRIVATE vaporview_sky_core)
vaporview_add_test(NAME telemetry_tcp_link_test COMMAND telemetry_tcp_link_test)

add_executable(sky_ground_simulation_e2e_test
    ${CMAKE_CURRENT_SOURCE_DIR}/sky_ground_simulation_e2e_test.cpp
)
target_include_directories(sky_ground_simulation_e2e_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(sky_ground_simulation_e2e_test PRIVATE
    vaporview_ground_device_core
    vaporview_water_calibration_core
    Qt6::Network
)
add_dependencies(sky_ground_simulation_e2e_test VaporViewSkyCore)
vaporview_add_test(NAME sky_ground_simulation_e2e_test COMMAND sky_ground_simulation_e2e_test)
vaporview_add_test(NAME sky_ground_long_session_e2e_test COMMAND sky_ground_simulation_e2e_test --long-session-v2)
vaporview_add_test(NAME sky_ground_unexpected_exit_e2e_test COMMAND sky_ground_simulation_e2e_test --unexpected-sky-exit)
set_tests_properties(sky_ground_unexpected_exit_e2e_test PROPERTIES
    TIMEOUT 90
    LABELS "integration;sky;tcp;logging"
)
set_tests_properties(sky_ground_long_session_e2e_test PROPERTIES
    TIMEOUT 120
    SKIP_RETURN_CODE 77
    LABELS "integration;sky;tcp;logging"
)
set_tests_properties(sky_ground_simulation_e2e_test PROPERTIES
    TIMEOUT 90
    LABELS "integration;sky;tcp"
)

add_executable(sky_cancellation_e2e_test sky_cancellation_e2e_test.cpp)
target_link_libraries(sky_cancellation_e2e_test PRIVATE vaporview_ground_device_core vaporview_sky_core)
vaporview_add_test(NAME sky_cancellation_e2e_test COMMAND sky_cancellation_e2e_test)
set_tests_properties(sky_cancellation_e2e_test PROPERTIES TIMEOUT 45 LABELS "integration;sky;tcp")

add_executable(sky_device_manager_simulation_test
    ${CMAKE_CURRENT_SOURCE_DIR}/sky_device_manager_simulation_test.cpp
)
target_include_directories(sky_device_manager_simulation_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(sky_device_manager_simulation_test PRIVATE vaporview_sky_core)
vaporview_add_test(NAME sky_device_manager_simulation_test COMMAND sky_device_manager_simulation_test)

add_executable(sky_session_recorder_test
    ${CMAKE_CURRENT_SOURCE_DIR}/sky_session_recorder_test.cpp
)
target_include_directories(sky_session_recorder_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(sky_session_recorder_test PRIVATE vaporview_sky_core)
vaporview_add_test(NAME sky_session_recorder_test COMMAND sky_session_recorder_test)

add_executable(sky_local_ipc_client_test
    ${CMAKE_CURRENT_SOURCE_DIR}/sky_local_ipc_client_test.cpp
)
target_include_directories(sky_local_ipc_client_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(sky_local_ipc_client_test PRIVATE vaporview_sky_tui)
vaporview_add_test(NAME sky_local_ipc_client_test COMMAND sky_local_ipc_client_test)

add_executable(sky_tui_controller_device_test
    ${CMAKE_CURRENT_SOURCE_DIR}/sky_tui_controller_device_test.cpp
)
target_include_directories(sky_tui_controller_device_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(sky_tui_controller_device_test PRIVATE vaporview_sky_tui)
vaporview_add_test(NAME sky_tui_controller_device_test COMMAND sky_tui_controller_device_test)

add_executable(sky_ipc_log_test
    ${CMAKE_CURRENT_SOURCE_DIR}/sky_ipc_log_test.cpp
)
target_include_directories(sky_ipc_log_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_link_libraries(sky_ipc_log_test PRIVATE
    vaporview_sky_core
    vaporview_sky_tui
    vaporview_logging
)
vaporview_add_test(NAME sky_ipc_log_test COMMAND sky_ipc_log_test)

add_executable(sky_tui_log_model_test
    ${CMAKE_CURRENT_SOURCE_DIR}/sky_tui_log_model_test.cpp
)
target_include_directories(sky_tui_log_model_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
)
target_compile_definitions(sky_tui_log_model_test PRIVATE
    VAPORVIEW_SKY_TUI_TESTING=1
)
target_link_libraries(sky_tui_log_model_test PRIVATE vaporview_sky_tui)
vaporview_add_test(NAME sky_tui_log_model_test COMMAND sky_tui_log_model_test)
set_tests_properties(sky_tui_log_model_test PROPERTIES
    TIMEOUT 30
    LABELS "fast;unit;logging;sky-tui"
)
add_executable(visual_text_label_test
    ${CMAKE_CURRENT_SOURCE_DIR}/visual_text_label_test.cpp
)
target_include_directories(visual_text_label_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(visual_text_label_test PRIVATE Qt6::Widgets)
vaporview_add_test(NAME visual_text_label_test COMMAND visual_text_label_test)

add_executable(session_time_format_test
    ${CMAKE_CURRENT_SOURCE_DIR}/session_time_format_test.cpp
)
target_link_libraries(session_time_format_test PRIVATE vaporview_ground_session_core)
vaporview_add_test(NAME session_time_format_test COMMAND session_time_format_test)

add_executable(device_rate_policy_test
    ${CMAKE_CURRENT_SOURCE_DIR}/device_rate_policy_test.cpp
)
target_link_libraries(device_rate_policy_test PRIVATE vaporview_ground_device_policy)
vaporview_add_test(NAME device_rate_policy_test COMMAND device_rate_policy_test)

add_executable(application_config_test
    ${CMAKE_CURRENT_SOURCE_DIR}/application_config_test.cpp
)
target_link_libraries(application_config_test PRIVATE vaporview_app_config)
vaporview_add_test(NAME application_config_test COMMAND application_config_test)

add_executable(rtk_serial_topology_test
    ${CMAKE_CURRENT_SOURCE_DIR}/rtk_serial_topology_test.cpp
)
target_link_libraries(rtk_serial_topology_test PRIVATE vaporview_ground_rtk Qt6::Network)
vaporview_add_test(NAME rtk_serial_topology_test COMMAND rtk_serial_topology_test)

add_executable(sky_command_execution_test ${CMAKE_CURRENT_SOURCE_DIR}/sky_command_execution_test.cpp)
target_link_libraries(sky_command_execution_test PRIVATE vaporview_sky_core)
vaporview_add_test(NAME sky_command_execution_test COMMAND sky_command_execution_test)
set_tests_properties(sky_command_execution_test PROPERTIES LABELS "fast;unit;protocol" TIMEOUT 15)

add_executable(device_control_sessions_test ${CMAKE_CURRENT_SOURCE_DIR}/device_control_sessions_test.cpp)
target_link_libraries(device_control_sessions_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME device_control_sessions_test COMMAND device_control_sessions_test)
set_tests_properties(device_control_sessions_test PROPERTIES LABELS "fast;unit;devices" TIMEOUT 30)

add_executable(rtk_config_dialog_test
    ${CMAKE_CURRENT_SOURCE_DIR}/rtk_config_dialog_test.cpp
)
target_link_libraries(rtk_config_dialog_test PRIVATE vaporview_ground_rtk Qt6::Network)
vaporview_add_test(NAME rtk_config_dialog_test COMMAND rtk_config_dialog_test)
set_tests_properties(rtk_config_dialog_test PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=windows")

add_executable(bounded_lru_cache_test
    ${CMAKE_CURRENT_SOURCE_DIR}/bounded_lru_cache_test.cpp
)
target_include_directories(bounded_lru_cache_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(bounded_lru_cache_test PRIVATE Qt6::Core)
vaporview_add_test(NAME bounded_lru_cache_test COMMAND bounded_lru_cache_test)

add_executable(bounded_byte_queue_test
    ${CMAKE_CURRENT_SOURCE_DIR}/bounded_byte_queue_test.cpp
)
target_include_directories(bounded_byte_queue_test PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(bounded_byte_queue_test PRIVATE Qt6::Core)
vaporview_add_test(NAME bounded_byte_queue_test COMMAND bounded_byte_queue_test)

add_executable(temperature_command_state_test
    ${CMAKE_CURRENT_SOURCE_DIR}/temperature_command_state_test.cpp
)
target_include_directories(temperature_command_state_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(temperature_command_state_test PRIVATE
    vaporview_ground_temperature_command_state
    vaporview_ground_main_support
    Qt6::Widgets
)
vaporview_add_test(NAME temperature_command_state_test COMMAND temperature_command_state_test)

add_executable(epsilon_protocol_test
    ${CMAKE_CURRENT_SOURCE_DIR}/epsilon_protocol_test.cpp
)
target_link_libraries(epsilon_protocol_test PRIVATE vaporview_sky_core vaporview_geo_core)
vaporview_add_test(NAME epsilon_protocol_test COMMAND epsilon_protocol_test)

add_executable(device_panel_coordinator_test
    ${CMAKE_CURRENT_SOURCE_DIR}/device_panel_coordinator_test.cpp
)
target_link_libraries(device_panel_coordinator_test PRIVATE vaporview_ground_widgets)
vaporview_add_test(NAME device_panel_coordinator_test COMMAND device_panel_coordinator_test)

add_executable(segmented_switch_button_test
    ${CMAKE_CURRENT_SOURCE_DIR}/segmented_switch_button_test.cpp
)
target_link_libraries(segmented_switch_button_test PRIVATE vaporview_ground_widgets)
vaporview_add_test(NAME segmented_switch_button_test COMMAND segmented_switch_button_test)

add_executable(session_core_test
    ${CMAKE_CURRENT_SOURCE_DIR}/session_core_test.cpp
)
target_link_libraries(session_core_test PRIVATE vaporview_ground_session_core)
vaporview_add_test(NAME session_core_test COMMAND session_core_test)
vaporview_add_test(NAME session_sdk_test COMMAND session_sdk_test)
set_tests_properties(session_sdk_test PROPERTIES LABELS "fast;unit;session" TIMEOUT 60)
if(Python3_Interpreter_FOUND AND Python3_VERSION VERSION_GREATER_EQUAL 3.8)
    vaporview_add_test(NAME session_sdk_python_test
        COMMAND ${Python3_EXECUTABLE} -B "${CMAKE_CURRENT_SOURCE_DIR}/session_sdk_python_test.py")
    set_tests_properties(session_sdk_python_test PROPERTIES
        ENVIRONMENT "PYTHONPATH=${CMAKE_SOURCE_DIR}/sdk/session/python;VAPORVIEW_TEST_SESSION_SDK_LIBRARY=$<TARGET_FILE:vaporview_session_sdk>"
        LABELS "fast;unit;session" TIMEOUT 60)
endif()

add_executable(session_format_test
    ${CMAKE_CURRENT_SOURCE_DIR}/session_format_test.cpp
)
target_link_libraries(session_format_test PRIVATE vaporview_session_format)
vaporview_add_test(NAME session_format_test COMMAND session_format_test)

add_executable(session_path_resolver_test
    ${CMAKE_CURRENT_SOURCE_DIR}/session_path_resolver_test.cpp
)
target_link_libraries(session_path_resolver_test PRIVATE vaporview_session_format)
vaporview_add_test(NAME session_path_resolver_test COMMAND session_path_resolver_test)

add_executable(session_timeline_model_test
    ${CMAKE_CURRENT_SOURCE_DIR}/session_timeline_model_test.cpp
)
target_link_libraries(session_timeline_model_test PRIVATE vaporview_ground_session_core)
vaporview_add_test(NAME session_timeline_model_test COMMAND session_timeline_model_test)

add_executable(session_export_trajectory_test
    ${CMAKE_CURRENT_SOURCE_DIR}/session_export_trajectory_test.cpp
)
target_link_libraries(session_export_trajectory_test PRIVATE vaporview_ground_session_core)
vaporview_add_test(NAME session_export_trajectory_test COMMAND session_export_trajectory_test)

add_executable(session_viewer_components_test
    ${CMAKE_CURRENT_SOURCE_DIR}/session_viewer_components_test.cpp
)
target_include_directories(session_viewer_components_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(session_viewer_components_test PRIVATE
    vaporview_ground_session_ui
    vaporview_ground_trajectory
)
add_dependencies(session_viewer_components_test VaporViewRuntimeResources)
vaporview_add_test(NAME session_viewer_components_test COMMAND session_viewer_components_test)

add_executable(ground_recording_service_test
    ${CMAKE_CURRENT_SOURCE_DIR}/ground_recording_service_test.cpp
)
target_link_libraries(ground_recording_service_test PRIVATE vaporview_ground_session_core)
vaporview_add_test(NAME ground_recording_service_test COMMAND ground_recording_service_test)

add_executable(waveform_points_per_frame_test
    ${CMAKE_CURRENT_SOURCE_DIR}/waveform_points_per_frame_test.cpp
)
target_link_libraries(waveform_points_per_frame_test PRIVATE
    vaporview_ground_session_core
    vaporview_sky_core
)
vaporview_add_test(NAME waveform_points_per_frame_test COMMAND waveform_points_per_frame_test)

add_executable(recording_schedule_controller_test
    ${CMAKE_CURRENT_SOURCE_DIR}/recording_schedule_controller_test.cpp
)
target_link_libraries(recording_schedule_controller_test PRIVATE vaporview_ground_session_core)
vaporview_add_test(NAME recording_schedule_controller_test COMMAND recording_schedule_controller_test)

add_executable(remote_telemetry_decoder_test
    ${CMAKE_CURRENT_SOURCE_DIR}/remote_telemetry_decoder_test.cpp
)
target_include_directories(remote_telemetry_decoder_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(remote_telemetry_decoder_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME remote_telemetry_decoder_test COMMAND remote_telemetry_decoder_test)

add_executable(remote_telemetry_state_test
    ${CMAKE_CURRENT_SOURCE_DIR}/remote_telemetry_state_test.cpp
)
target_link_libraries(remote_telemetry_state_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME remote_telemetry_state_test COMMAND remote_telemetry_state_test)

add_executable(rtcm_observability_test rtcm_observability_test.cpp)
add_executable(navigation_correction_recording_test navigation_correction_recording_test.cpp)
target_link_libraries(navigation_correction_recording_test PRIVATE vaporview_ground_session_core vaporview_sky_core)
vaporview_add_test(NAME navigation_correction_recording_test COMMAND navigation_correction_recording_test)
set_tests_properties(navigation_correction_recording_test PROPERTIES LABELS "navigation;session;integration" TIMEOUT 30)
target_link_libraries(rtcm_observability_test PRIVATE vaporview_ground_device_core vaporview_sky_core)
vaporview_add_test(NAME rtcm_observability_test COMMAND rtcm_observability_test)
set_tests_properties(rtcm_observability_test PROPERTIES LABELS "rtcm;telemetry;integration" TIMEOUT 30)

add_executable(local_device_connection_controller_test
    ${CMAKE_CURRENT_SOURCE_DIR}/local_device_connection_controller_test.cpp
)
target_link_libraries(local_device_connection_controller_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME local_device_connection_controller_test COMMAND local_device_connection_controller_test)

add_executable(local_connection_coordinator_test
    ${CMAKE_CURRENT_SOURCE_DIR}/local_connection_coordinator_test.cpp
)
target_link_libraries(local_connection_coordinator_test PRIVATE vaporview_ground_device_core Qt6::Core)
vaporview_add_test(NAME local_connection_coordinator_test COMMAND local_connection_coordinator_test)

add_executable(ui_test_mode_model_test
    ${CMAKE_CURRENT_SOURCE_DIR}/ui_test_mode_model_test.cpp
)
target_link_libraries(ui_test_mode_model_test PRIVATE vaporview_ground_device_core Qt6::Core)
vaporview_add_test(NAME ui_test_mode_model_test COMMAND ui_test_mode_model_test)

add_executable(imu_configuration_service_test
    ${CMAKE_CURRENT_SOURCE_DIR}/imu_configuration_service_test.cpp
)
target_link_libraries(imu_configuration_service_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME imu_configuration_service_test COMMAND imu_configuration_service_test)

add_executable(serial_port_detection_service_test
    ${CMAKE_CURRENT_SOURCE_DIR}/serial_port_detection_service_test.cpp
)
target_link_libraries(serial_port_detection_service_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME serial_port_detection_service_test COMMAND serial_port_detection_service_test)

vaporview_add_test(
    NAME local_device_config_source_audit_test
    COMMAND ${CMAKE_COMMAND}
        -DVAPORVIEW_SOURCE_DIR=${CMAKE_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/local_device_config_source_audit.cmake
)

vaporview_add_test(
    NAME sky_link_config_source_audit_test
    COMMAND ${CMAKE_COMMAND}
        -DVAPORVIEW_SOURCE_DIR=${CMAKE_SOURCE_DIR}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/sky_link_config_source_audit.cmake
)

add_executable(app_stylesheet_test ${CMAKE_CURRENT_SOURCE_DIR}/app_stylesheet_test.cpp)
target_link_libraries(app_stylesheet_test PRIVATE vaporview_app_theme)
vaporview_add_test(NAME app_stylesheet_test COMMAND app_stylesheet_test)

add_executable(main_window_layout_test
    ${CMAKE_CURRENT_SOURCE_DIR}/main_window_layout_test.cpp
)
target_include_directories(main_window_layout_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_compile_definitions(main_window_layout_test PRIVATE
    VAPORVIEW_MAIN_WINDOW_TESTING=1
)
target_link_libraries(main_window_layout_test PRIVATE vaporview_main_window Qt6::Network)
add_dependencies(main_window_layout_test VaporViewRuntimeResources)
if(VAPORVIEW_ENABLE_OSGEARTH AND WIN32)
    vaporview_stage_osgearth_runtime(main_window_layout_test)
endif()
add_custom_command(TARGET main_window_layout_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:main_window_layout_test>/resources
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/resources/modern_style.qss
        $<TARGET_FILE_DIR:main_window_layout_test>/resources/modern_style.qss
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/resources/combo_arrow_down.xpm
        $<TARGET_FILE_DIR:main_window_layout_test>/resources/combo_arrow_down.xpm
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/resources/combo_arrow_up.xpm
        $<TARGET_FILE_DIR:main_window_layout_test>/resources/combo_arrow_up.xpm
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_SOURCE_DIR}/resources/lucide
        $<TARGET_FILE_DIR:main_window_layout_test>/resources/lucide
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_SOURCE_DIR}/resources/VaproViewLOGO
        $<TARGET_FILE_DIR:main_window_layout_test>/resources/VaproViewLOGO
    COMMENT "Copying resources for main_window_layout_test"
)
vaporview_add_test(NAME main_window_layout_test COMMAND main_window_layout_test)
vaporview_add_test(NAME session_viewer_data_export_ui_test
    COMMAND main_window_layout_test --session-data-export-only)
set_tests_properties(session_viewer_data_export_ui_test PROPERTIES
    LABELS "integration;session-viewer;ui" TIMEOUT 60 RUN_SERIAL TRUE)
vaporview_add_test(NAME home_overview_language_layout_test
    COMMAND main_window_layout_test --home-overview-language-only
)
vaporview_add_test(NAME home_appearance_layout_test
    COMMAND main_window_layout_test --home-appearance-only
)
vaporview_add_test(NAME ai8_editor_width_layout_test
    COMMAND main_window_layout_test --ai8-editors-only
)
vaporview_add_test(NAME home_maximum_value_widths_test
    COMMAND main_window_layout_test --home-maximum-values-only
)
vaporview_add_test(NAME home_three_column_layout_test
    COMMAND main_window_layout_test --home-three-column-only
)
vaporview_add_test(NAME home_epsilon_maximize_test
    COMMAND main_window_layout_test --home-epsilon-maximize-only
)
vaporview_add_test(NAME home_motion_width_layout_test
    COMMAND main_window_layout_test --home-motion-width-only
)
vaporview_add_test(NAME input_arrow_style_test
    COMMAND main_window_layout_test --input-arrows-only
)
vaporview_add_test(NAME combination_navigation_page_test
    COMMAND main_window_layout_test --combination-navigation-only
)
vaporview_add_test(NAME combination_navigation_appearance_test
    COMMAND main_window_layout_test --combination-navigation-appearance-only
)

add_executable(main_window_hover_responsiveness_test main_window_hover_responsiveness_test.cpp)
target_include_directories(main_window_hover_responsiveness_test PRIVATE ${CMAKE_SOURCE_DIR}/include ${CMAKE_SOURCE_DIR}/src)
target_compile_definitions(main_window_hover_responsiveness_test PRIVATE VAPORVIEW_MAIN_WINDOW_TESTING=1)
target_link_libraries(main_window_hover_responsiveness_test PRIVATE vaporview_main_window vaporview_app_config Qt6::Widgets)
add_dependencies(main_window_hover_responsiveness_test VaporViewRuntimeResources)
if(VAPORVIEW_ENABLE_OSGEARTH AND WIN32)
    vaporview_stage_osgearth_runtime(main_window_hover_responsiveness_test)
endif()
vaporview_add_test(NAME main_window_hover_responsiveness_test COMMAND main_window_hover_responsiveness_test)
set_tests_properties(main_window_hover_responsiveness_test PROPERTIES
    LABELS "fast;ui;main-window" TIMEOUT 60 RUN_SERIAL TRUE)

add_executable(device_config_layout_test
    ${CMAKE_CURRENT_SOURCE_DIR}/device_config_layout_test.cpp
)
target_include_directories(device_config_layout_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_compile_definitions(device_config_layout_test PRIVATE
    VAPORVIEW_MAIN_WINDOW_TESTING=1
)
target_link_libraries(device_config_layout_test PRIVATE vaporview_main_window Qt6::Network)
add_dependencies(device_config_layout_test VaporViewRuntimeResources)
vaporview_add_test(NAME device_config_layout_test COMMAND device_config_layout_test)
vaporview_add_test(NAME h300_config_layout_test COMMAND device_config_layout_test --h300-config)
vaporview_add_test(NAME device_config_motion_layout_test COMMAND device_config_layout_test --motion-width-only)
vaporview_add_test(NAME device_config_popup_test COMMAND device_config_layout_test --device-popups-only)
vaporview_add_test(NAME device_config_dark_popup_test COMMAND device_config_layout_test --device-popups-only --dark-popups)

add_executable(epsilon_config_panel_test
    ${CMAKE_CURRENT_SOURCE_DIR}/epsilon_config_panel_test.cpp
)
target_include_directories(epsilon_config_panel_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(epsilon_config_panel_test PRIVATE vaporview_main_window)
vaporview_add_test(NAME epsilon_config_panel_test COMMAND epsilon_config_panel_test)
vaporview_add_test(NAME epsilon_config_panel_100dpi_test COMMAND epsilon_config_panel_test --dpi-check 1.0)
vaporview_add_test(NAME epsilon_config_panel_130dpi_test COMMAND epsilon_config_panel_test --dpi-check 1.3)
set_tests_properties(epsilon_config_panel_test epsilon_config_panel_100dpi_test epsilon_config_panel_130dpi_test
    PROPERTIES LABELS "integration;ui;navigation" TIMEOUT 90)
set_tests_properties(epsilon_config_panel_100dpi_test PROPERTIES ENVIRONMENT "QT_SCREEN_SCALE_FACTORS=1;QT_ENABLE_HIGHDPI_SCALING=0;QT_FONT_DPI=96")
set_tests_properties(epsilon_config_panel_130dpi_test PROPERTIES ENVIRONMENT "QT_SCREEN_SCALE_FACTORS=1.3")

add_executable(navigation_status_panel_test
    ${CMAKE_CURRENT_SOURCE_DIR}/navigation_status_panel_test.cpp
)
target_include_directories(navigation_status_panel_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(navigation_status_panel_test PRIVATE vaporview_main_window)
vaporview_add_test(NAME navigation_status_panel_test COMMAND navigation_status_panel_test)

add_executable(title_application_menu_test
    ${CMAKE_CURRENT_SOURCE_DIR}/title_application_menu_test.cpp
)
add_executable(storage_manager_test storage_manager_test.cpp)
target_link_libraries(storage_manager_test PRIVATE vaporview_main_window vaporview_sky_core Qt6::Concurrent)
vaporview_add_test(NAME storage_manager_test COMMAND storage_manager_test)
target_include_directories(title_application_menu_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_compile_definitions(title_application_menu_test PRIVATE
    VAPORVIEW_MAIN_WINDOW_TESTING=1
)
target_link_libraries(title_application_menu_test PRIVATE vaporview_main_window)
add_dependencies(title_application_menu_test VaporViewRuntimeResources)
vaporview_add_test(NAME title_application_menu_test COMMAND title_application_menu_test)
vaporview_add_test(NAME developer_options_test COMMAND title_application_menu_test --developer-options-only)
set_tests_properties(title_application_menu_test developer_options_test PROPERTIES
    TIMEOUT 120
    LABELS "integration;slow;ui;main-window;title-menu"
)

add_executable(ui_test_mode_window_test
    ${CMAKE_CURRENT_SOURCE_DIR}/ui_test_mode_window_test.cpp
)
target_include_directories(ui_test_mode_window_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_compile_definitions(ui_test_mode_window_test PRIVATE VAPORVIEW_MAIN_WINDOW_TESTING=1)
target_link_libraries(ui_test_mode_window_test PRIVATE vaporview_main_window Qt6::Network)
add_dependencies(ui_test_mode_window_test VaporViewRuntimeResources)
vaporview_add_test(NAME ui_test_mode_window_test COMMAND ui_test_mode_window_test)
vaporview_add_test(NAME ui_test_session_replay_test COMMAND ui_test_mode_window_test --session-replay-only)
vaporview_add_test(NAME ui_test_navigation_coverage_test
    COMMAND ui_test_mode_window_test --navigation-coverage-only
)
vaporview_add_test(NAME dark_epsilon_layout_test
    COMMAND ui_test_mode_window_test --dark-epsilon-layout-only
)

add_executable(update_check_dialog_test
    ${CMAKE_CURRENT_SOURCE_DIR}/update_check_dialog_test.cpp
)
target_include_directories(update_check_dialog_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(update_check_dialog_test PRIVATE
    vaporview_main_window
    Qt6::Network
)
add_dependencies(update_check_dialog_test VaporViewRuntimeResources)
if(VAPORVIEW_ENABLE_OSGEARTH AND WIN32)
    vaporview_stage_osgearth_runtime(update_check_dialog_test)
endif()
add_custom_command(TARGET update_check_dialog_test POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory $<TARGET_FILE_DIR:update_check_dialog_test>/resources
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/resources/modern_style.qss
        $<TARGET_FILE_DIR:update_check_dialog_test>/resources/modern_style.qss
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/resources/combo_arrow_down.xpm
        $<TARGET_FILE_DIR:update_check_dialog_test>/resources/combo_arrow_down.xpm
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${CMAKE_SOURCE_DIR}/resources/combo_arrow_up.xpm
        $<TARGET_FILE_DIR:update_check_dialog_test>/resources/combo_arrow_up.xpm
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_SOURCE_DIR}/resources/lucide
        $<TARGET_FILE_DIR:update_check_dialog_test>/resources/lucide
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_SOURCE_DIR}/resources/VaproViewLOGO
        $<TARGET_FILE_DIR:update_check_dialog_test>/resources/VaproViewLOGO
    COMMENT "Copying resources for update_check_dialog_test"
)
vaporview_add_test(NAME update_check_dialog_test COMMAND update_check_dialog_test)

add_executable(ifw_update_status_test
    ${CMAKE_CURRENT_SOURCE_DIR}/ifw_update_status_test.cpp
)
target_include_directories(ifw_update_status_test PRIVATE
    ${CMAKE_SOURCE_DIR}/src
)
vaporview_add_test(NAME ifw_update_status_test COMMAND ifw_update_status_test)

if(WIN32)
    add_executable(manifest_policy_test
        ${CMAKE_CURRENT_SOURCE_DIR}/manifest_policy_test.cpp
    )
    target_compile_definitions(manifest_policy_test PRIVATE
        VAPORVIEW_BINARY_DIR="${CMAKE_BINARY_DIR}"
        UNICODE
        _UNICODE
    )
    add_dependencies(manifest_policy_test
        VaporView
        VaporViewSky
        VaporViewSkyCore
        VaporViewSkyTui
        VaporViewUpdateRelauncher
        VaporViewPermissionTool
    )
    vaporview_add_test(NAME manifest_policy_test COMMAND manifest_policy_test)
    set_tests_properties(manifest_policy_test PROPERTIES
        TIMEOUT 30
        LABELS "fast;integration;windows;manifest"
    )

    add_executable(permission_tool_test
        ${CMAKE_CURRENT_SOURCE_DIR}/permission_tool_test.cpp
    )
    target_compile_definitions(permission_tool_test PRIVATE
        VAPORVIEW_BINARY_DIR="${CMAKE_BINARY_DIR}"
        UNICODE
        _UNICODE
    )
    target_link_libraries(permission_tool_test PRIVATE advapi32)
    add_dependencies(permission_tool_test VaporViewPermissionTool)
    vaporview_add_test(NAME permission_tool_test COMMAND permission_tool_test)
    set_tests_properties(permission_tool_test PROPERTIES
        TIMEOUT 120
        LABELS "integration;windows;acl"
    )

    add_executable(relauncher_probe_child WIN32
        ${CMAKE_CURRENT_SOURCE_DIR}/relauncher_probe_child.cpp
    )
    target_compile_definitions(relauncher_probe_child PRIVATE UNICODE _UNICODE)
    target_link_libraries(relauncher_probe_child PRIVATE shell32)

    add_executable(update_relauncher_elevation_test
        ${CMAKE_CURRENT_SOURCE_DIR}/update_relauncher_elevation_test.cpp
    )
    target_compile_definitions(update_relauncher_elevation_test PRIVATE
        VAPORVIEW_BINARY_DIR="${CMAKE_BINARY_DIR}"
        UNICODE
        _UNICODE
    )
    add_dependencies(update_relauncher_elevation_test
        VaporViewUpdateRelauncher
        relauncher_probe_child
    )
    vaporview_add_test(NAME update_relauncher_standard_parent_test
        COMMAND update_relauncher_elevation_test standard
    )
    vaporview_add_test(NAME update_relauncher_elevated_parent_test
        COMMAND update_relauncher_elevation_test elevated
    )
    set_tests_properties(update_relauncher_standard_parent_test PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 120
        LABELS "integration;windows;relauncher"
    )
    set_tests_properties(update_relauncher_elevated_parent_test PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 120
        LABELS "integration;windows;relauncher"
    )

    vaporview_add_test(NAME ifw_staging_test
        COMMAND powershell -ExecutionPolicy Bypass
                -File ${CMAKE_CURRENT_SOURCE_DIR}/ifw_staging_test.ps1
                -StageDir ${CMAKE_BINARY_DIR}/ifw-work/stage
                -WorkDir ${CMAKE_BINARY_DIR}/ifw-work
    )
    set_tests_properties(ifw_staging_test PROPERTIES
        SKIP_RETURN_CODE 77
        TIMEOUT 60
        LABELS "integration;windows;ifw"
    )
endif()

add_executable(main_window_session_viewer_test
    ${CMAKE_CURRENT_SOURCE_DIR}/main_window_session_viewer_test.cpp
)
target_include_directories(main_window_session_viewer_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(main_window_session_viewer_test PRIVATE vaporview_main_window)
add_dependencies(main_window_session_viewer_test VaporViewRuntimeResources)
if(VAPORVIEW_ENABLE_OSGEARTH AND WIN32)
    vaporview_stage_osgearth_runtime(main_window_session_viewer_test)
endif()
vaporview_add_test(NAME main_window_session_viewer_test COMMAND main_window_session_viewer_test)

add_executable(session_viewer_calibration_test session_viewer_calibration_test.cpp)
target_link_libraries(session_viewer_calibration_test PRIVATE vaporview_ground_session_ui Qt6::Network
    vaporview_water_calibration_core vaporview_fpga_device_core)
add_dependencies(session_viewer_calibration_test VaporViewRuntimeResources)
vaporview_add_test(NAME session_viewer_calibration_test COMMAND session_viewer_calibration_test)
set_tests_properties(session_viewer_calibration_test PROPERTIES LABELS "integration;session-viewer;calibration;ui" TIMEOUT 60)

add_executable(session_viewer_theme_test
    ${CMAKE_CURRENT_SOURCE_DIR}/session_viewer_theme_test.cpp
)
target_include_directories(session_viewer_theme_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(session_viewer_theme_test PRIVATE
    Qt6::Network
    vaporview_app_theme
    vaporview_ground_session_ui
    vaporview_ground_trajectory
    vaporview_ground_wave
)
add_dependencies(session_viewer_theme_test VaporViewRuntimeResources)
vaporview_add_test(NAME session_viewer_io_test
    COMMAND session_viewer_theme_test --group io)
vaporview_add_test(NAME session_viewer_window_state_test
    COMMAND session_viewer_theme_test --group window-state)
vaporview_add_test(NAME session_viewer_trajectory_test
    COMMAND session_viewer_theme_test --group trajectory)
vaporview_add_test(NAME session_viewer_theme_test
    COMMAND session_viewer_theme_test --group theme)
vaporview_add_test(NAME session_viewer_plot_mode_test
    COMMAND session_viewer_theme_test --group plot-mode)
set_tests_properties(session_viewer_plot_mode_test PROPERTIES
    LABELS "integration;session-viewer;ui" TIMEOUT 120)

if(VAPORVIEW_ENABLE_OSGEARTH)
    add_executable(map_tile_retention_test ${CMAKE_CURRENT_SOURCE_DIR}/map_tile_retention_test.cpp
        ${CMAKE_SOURCE_DIR}/src/map3d/MapTileRetention.cpp)
    target_include_directories(map_tile_retention_test PRIVATE ${CMAKE_SOURCE_DIR}/src/map3d)
    target_link_libraries(map_tile_retention_test PRIVATE Qt6::Core)
    vaporview_add_test(NAME map_tile_retention_test COMMAND map_tile_retention_test)

    add_executable(eox_sentinel2_layer_test
        ${CMAKE_CURRENT_SOURCE_DIR}/eox_sentinel2_layer_test.cpp
    )
    target_include_directories(eox_sentinel2_layer_test PRIVATE
        ${CMAKE_SOURCE_DIR}/src/map3d
        ${CMAKE_SOURCE_DIR}/include
    )
    target_link_libraries(eox_sentinel2_layer_test PRIVATE vaporview_map3d_osgearth)
    vaporview_add_test(NAME eox_sentinel2_layer_test COMMAND eox_sentinel2_layer_test)

    add_executable(map_data_manager_test
        ${CMAKE_CURRENT_SOURCE_DIR}/map_data_manager_test.cpp
    )
    target_include_directories(map_data_manager_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
    )
    target_link_libraries(map_data_manager_test PRIVATE vaporview_map3d_osgearth)
    vaporview_add_test(NAME map_data_manager_test COMMAND map_data_manager_test)

    add_executable(map_resource_manifest_test
        ${CMAKE_CURRENT_SOURCE_DIR}/map_resource_manifest_test.cpp
    )
    target_include_directories(map_resource_manifest_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
    )
    target_link_libraries(map_resource_manifest_test PRIVATE vaporview_map3d_osgearth)
    vaporview_add_test(NAME map_resource_manifest_test COMMAND map_resource_manifest_test)

    add_executable(map_resource_download_test
        ${CMAKE_CURRENT_SOURCE_DIR}/map_resource_download_test.cpp
    )
    target_include_directories(map_resource_download_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
    )
    target_link_libraries(map_resource_download_test PRIVATE
        vaporview_map3d_osgearth
        Qt6::Network
    )
    vaporview_add_test(NAME map_resource_download_test COMMAND map_resource_download_test)

    add_executable(trajectory_3d_layer_test
        ${CMAKE_CURRENT_SOURCE_DIR}/trajectory_3d_layer_test.cpp
    )
    target_include_directories(trajectory_3d_layer_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
    )
    target_link_libraries(trajectory_3d_layer_test PRIVATE vaporview_map3d_osgearth)
    vaporview_add_test(NAME trajectory_3d_layer_test COMMAND trajectory_3d_layer_test)

    add_executable(trajectory_3d_layer_benchmark EXCLUDE_FROM_ALL
        ${CMAKE_CURRENT_SOURCE_DIR}/trajectory_3d_layer_benchmark.cpp
    )
    target_include_directories(trajectory_3d_layer_benchmark PRIVATE
        ${CMAKE_SOURCE_DIR}/include
    )
    target_link_libraries(trajectory_3d_layer_benchmark PRIVATE vaporview_map3d_osgearth)

    add_executable(aircraft_3d_layer_test
        ${CMAKE_CURRENT_SOURCE_DIR}/aircraft_3d_layer_test.cpp
    )
    target_include_directories(aircraft_3d_layer_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
    )
    target_link_libraries(aircraft_3d_layer_test PRIVATE vaporview_map3d_osgearth)
    vaporview_add_test(NAME aircraft_3d_layer_test COMMAND aircraft_3d_layer_test)

    add_executable(aircraft_heading_test
        ${CMAKE_CURRENT_SOURCE_DIR}/aircraft_heading_test.cpp
    )
    target_include_directories(aircraft_heading_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
    )
    target_link_libraries(aircraft_heading_test PRIVATE vaporview_map3d_osgearth)
    vaporview_add_test(NAME aircraft_heading_test COMMAND aircraft_heading_test)

    add_executable(map3d_window_smoke_test
        ${CMAKE_CURRENT_SOURCE_DIR}/map3d_window_smoke_test.cpp
    )
    target_include_directories(map3d_window_smoke_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/src
    )
    target_link_libraries(map3d_window_smoke_test PRIVATE
        vaporview_map3d_osgearth
        vaporview_ground_map
    )
    if(WIN32)
        vaporview_stage_osgearth_runtime(map3d_window_smoke_test)
    endif()
    vaporview_add_test(NAME map3d_window_smoke_test COMMAND map3d_window_smoke_test)
    vaporview_add_test(NAME map3d_profile_axis_test COMMAND map3d_window_smoke_test --chart-axis)

    add_executable(map3d_frame_pacing_test map3d_frame_pacing_test.cpp)
    target_include_directories(map3d_frame_pacing_test PRIVATE ${CMAKE_SOURCE_DIR}/include ${CMAKE_SOURCE_DIR}/src)
    target_link_libraries(map3d_frame_pacing_test PRIVATE vaporview_map3d_osgearth vaporview_ground_map vaporview_app_config Qt6::Widgets)
    if(WIN32)
        vaporview_stage_osgearth_runtime(map3d_frame_pacing_test)
    endif()
    vaporview_add_test(NAME map3d_frame_pacing_test COMMAND map3d_frame_pacing_test)
    set_tests_properties(map3d_frame_pacing_test PROPERTIES LABELS "fast;unit;3d" TIMEOUT 60)

    add_executable(map3d_real_data_load_test
        ${CMAKE_CURRENT_SOURCE_DIR}/map3d_real_data_load_test.cpp
    )
    target_include_directories(map3d_real_data_load_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
    )
    target_compile_definitions(map3d_real_data_load_test PRIVATE
        VAPORVIEW_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    target_link_libraries(map3d_real_data_load_test PRIVATE vaporview_map3d_osgearth)
    if(WIN32)
        vaporview_stage_osgearth_runtime(map3d_real_data_load_test)
    endif()
    vaporview_add_test(NAME map3d_real_data_load_test COMMAND map3d_real_data_load_test)
    set_tests_properties(map3d_real_data_load_test PROPERTIES
        SKIP_RETURN_CODE 77
    )

    add_executable(map3d_real_window_close_test
        ${CMAKE_CURRENT_SOURCE_DIR}/map3d_real_window_close_test.cpp
    )
    if(WIN32)
        target_link_libraries(map3d_real_window_close_test PRIVATE imm32)
    endif()
    target_include_directories(map3d_real_window_close_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
    )
    target_compile_definitions(map3d_real_window_close_test PRIVATE
        VAPORVIEW_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    target_link_libraries(map3d_real_window_close_test PRIVATE
        vaporview_map3d_osgearth
        vaporview_ground_map
    )
    if(WIN32)
        vaporview_stage_osgearth_runtime(map3d_real_window_close_test)
    endif()
    vaporview_add_test(NAME map3d_real_window_close_test COMMAND map3d_real_window_close_test)
    vaporview_add_test(NAME map3d_async_cancel_test COMMAND map3d_real_window_close_test --cancelled-assets-only)
    set_tests_properties(map3d_async_cancel_test PROPERTIES LABELS "integration;map3d;ui" TIMEOUT 30)
    set_tests_properties(map3d_real_window_close_test PROPERTIES
        SKIP_RETURN_CODE 77
    )

    add_executable(main_window_map3d_live_test
        ${CMAKE_CURRENT_SOURCE_DIR}/main_window_map3d_live_test.cpp
    )
    target_include_directories(main_window_map3d_live_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/src
    )
    target_compile_definitions(main_window_map3d_live_test PRIVATE
        VAPORVIEW_MAIN_WINDOW_TESTING=1
    )
    target_link_libraries(main_window_map3d_live_test PRIVATE vaporview_main_window)
    add_dependencies(main_window_map3d_live_test VaporViewRuntimeResources)
    if(WIN32)
        vaporview_stage_osgearth_runtime(main_window_map3d_live_test)
    endif()
    vaporview_add_test(NAME main_window_map3d_live_test COMMAND main_window_map3d_live_test)

    add_executable(main_window_map3d_open_test
        ${CMAKE_CURRENT_SOURCE_DIR}/main_window_map3d_open_test.cpp
    )
    target_include_directories(main_window_map3d_open_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/src
    )
    target_compile_definitions(main_window_map3d_open_test PRIVATE
        VAPORVIEW_MAIN_WINDOW_TESTING=1
    )
    target_link_libraries(main_window_map3d_open_test PRIVATE
        vaporview_main_window
        vaporview_map3d_osgearth
    )
    add_dependencies(main_window_map3d_open_test VaporViewRuntimeResources)
    if(WIN32)
        vaporview_stage_osgearth_runtime(main_window_map3d_open_test)
    endif()
    vaporview_add_test(NAME main_window_map3d_open_test COMMAND main_window_map3d_open_test)
    vaporview_add_test(NAME main_window_map3d_open_performance_test COMMAND main_window_map3d_open_test --performance-matrix)
    set_tests_properties(main_window_map3d_open_performance_test PROPERTIES LABELS "integration;3d;ui;performance" TIMEOUT 150 RUN_SERIAL TRUE)

    add_executable(main_window_map3d_hover_benchmark_test main_window_map3d_hover_benchmark_test.cpp)
    target_include_directories(main_window_map3d_hover_benchmark_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/src
    )
    target_compile_definitions(main_window_map3d_hover_benchmark_test PRIVATE
        VAPORVIEW_MAIN_WINDOW_TESTING=1
        VAPORVIEW_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    target_link_libraries(main_window_map3d_hover_benchmark_test PRIVATE
        vaporview_main_window
        vaporview_map3d_osgearth
    )
    add_dependencies(main_window_map3d_hover_benchmark_test VaporViewRuntimeResources)
    if(WIN32)
        vaporview_stage_osgearth_runtime(main_window_map3d_hover_benchmark_test)
    endif()
    vaporview_add_test(NAME main_window_map3d_hover_benchmark_test COMMAND main_window_map3d_hover_benchmark_test --smoke)
    set_tests_properties(main_window_map3d_hover_benchmark_test PROPERTIES
        LABELS "integration;3d;ui;performance" TIMEOUT 120 RUN_SERIAL TRUE)

    add_executable(main_window_map3d_real_close_test
        ${CMAKE_CURRENT_SOURCE_DIR}/main_window_map3d_real_close_test.cpp
    )
    target_include_directories(main_window_map3d_real_close_test PRIVATE
        ${CMAKE_SOURCE_DIR}/include
        ${CMAKE_SOURCE_DIR}/src
    )
    target_compile_definitions(main_window_map3d_real_close_test PRIVATE
        VAPORVIEW_MAIN_WINDOW_TESTING=1
        VAPORVIEW_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    )
    target_link_libraries(main_window_map3d_real_close_test PRIVATE
        vaporview_main_window
        vaporview_map3d_osgearth
    )
    add_dependencies(main_window_map3d_real_close_test VaporViewRuntimeResources)
    if(WIN32)
        vaporview_stage_osgearth_runtime(main_window_map3d_real_close_test)
    endif()
    vaporview_add_test(NAME main_window_map3d_real_close_test COMMAND main_window_map3d_real_close_test)
    set_tests_properties(main_window_map3d_real_close_test PROPERTIES
        SKIP_RETURN_CODE 77
    )
endif()

add_executable(vaporview_startup_test
    ${CMAKE_CURRENT_SOURCE_DIR}/vaporview_startup_test.cpp
)
target_link_libraries(vaporview_startup_test PRIVATE Qt6::Core)
vaporview_add_test(NAME vaporview_startup_test COMMAND vaporview_startup_test)
set_tests_properties(vaporview_startup_test PROPERTIES
    SKIP_RETURN_CODE 77
)

add_executable(startup_splash_test
    ${CMAKE_CURRENT_SOURCE_DIR}/startup_splash_test.cpp
    ${CMAKE_SOURCE_DIR}/src/app/StartupSplash.cpp
    ${CMAKE_SOURCE_DIR}/src/app/StartupSplash.h
    ${CMAKE_SOURCE_DIR}/resources/vaporview_startup.qrc
)
target_include_directories(startup_splash_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)
target_link_libraries(startup_splash_test PRIVATE
    vaporview_logging
    Qt6::Widgets
    Qt6::Svg
)
vaporview_add_test(NAME startup_splash_test COMMAND startup_splash_test)

set(VAPORVIEW_FAST_UNIT_TESTS
    trajectory_buffer_test
    trajectory_quality_test
    trajectory_heatmap_test
    trajectory_replay_test
    session_track_reader_test
    coordinate_transform_test
    height_reference_test
    tcp_wave_encoding_test
    temperature_controller_protocol_test
    ai8_temperature_controller_protocol_test
    ai8_temperature_controller_collector_test
    ai8_temperature_controller_panel_test
    temperature_controller_panel_test
    rd105_device_session_test
    lifecycle_breadcrumb_test
    telemetry_codec_test
    telemetry_tcp_link_test
    sky_device_manager_simulation_test
    sky_session_recorder_test
    sky_tui_controller_device_test
    visual_text_label_test
    segmented_switch_button_test
    session_time_format_test
    device_rate_policy_test
    application_config_test
    rtk_serial_topology_test
    rtk_config_dialog_test
    bounded_lru_cache_test
    bounded_byte_queue_test
    temperature_command_state_test
    epsilon_protocol_test
    session_format_test
    session_path_resolver_test
    session_timeline_model_test
    session_export_trajectory_test
    ground_recording_service_test
    recording_schedule_controller_test
    remote_telemetry_decoder_test
    remote_telemetry_state_test
    local_device_connection_controller_test
    ui_test_mode_model_test
    imu_configuration_service_test
    serial_port_detection_service_test
    single_level_popup_menu_test
    app_stylesheet_test
)
set_tests_properties(${VAPORVIEW_FAST_UNIT_TESTS} PROPERTIES TIMEOUT 30)
set_property(TEST ${VAPORVIEW_FAST_UNIT_TESTS} PROPERTY LABELS fast unit)
set_tests_properties(sky_local_ipc_client_test PROPERTIES LABELS "unit;sky" TIMEOUT 90)
set_tests_properties(epsilon_device_session_test PROPERTIES LABELS "integration;protocol;slow" TIMEOUT 120)
set_property(TEST lifecycle_breadcrumb_test APPEND PROPERTY LABELS logging)

set(VAPORVIEW_FAST_INTEGRATION_TESTS
    map_data_script_test
    device_panel_coordinator_test
    tcp_wave_panel_test
    startup_splash_test
    vaporview_startup_test
)
set_tests_properties(${VAPORVIEW_FAST_INTEGRATION_TESTS} PROPERTIES TIMEOUT 60)
set_property(TEST ${VAPORVIEW_FAST_INTEGRATION_TESTS} PROPERTY LABELS fast integration)

set(VAPORVIEW_SLOW_UI_TESTS
    device_config_layout_test
    main_window_layout_test
    home_overview_language_layout_test
    home_appearance_layout_test
    home_maximum_value_widths_test
    home_three_column_layout_test
    home_motion_width_layout_test
    input_arrow_style_test
    combination_navigation_page_test
    combination_navigation_appearance_test
    navigation_status_panel_test
    ui_test_mode_window_test
    ui_test_navigation_coverage_test
    dark_epsilon_layout_test
    main_window_session_viewer_test
    session_viewer_io_test
    session_viewer_window_state_test
    session_viewer_trajectory_test
    session_viewer_theme_test
    session_viewer_components_test
)
set_tests_properties(${VAPORVIEW_SLOW_UI_TESTS} PROPERTIES
    TIMEOUT 120
    RUN_SERIAL TRUE
)
set_property(TEST ${VAPORVIEW_SLOW_UI_TESTS} PROPERTY LABELS integration slow ui)

set_property(TEST map_data_script_test APPEND PROPERTY LABELS script)
set_property(TEST tcp_wave_encoding_test tcp_wave_panel_test APPEND PROPERTY LABELS tcp-wave)
set_property(TEST device_panel_coordinator_test APPEND PROPERTY LABELS ground-widgets)
set_property(TEST segmented_switch_button_test APPEND PROPERTY LABELS ground-widgets ui)
set_property(TEST single_level_popup_menu_test APPEND PROPERTY LABELS ui menu accessibility)
set_property(TEST ai8_temperature_controller_panel_test temperature_controller_panel_test APPEND PROPERTY LABELS ground-widgets ui)
set_property(TEST
    temperature_controller_protocol_test
    ai8_temperature_controller_protocol_test
    ai8_temperature_controller_collector_test
    epsilon_protocol_test
    telemetry_codec_test
    telemetry_tcp_link_test
    APPEND PROPERTY LABELS protocol
)
set_property(TEST
    main_window_layout_test
    device_config_layout_test
    home_overview_language_layout_test
    home_appearance_layout_test
    input_arrow_style_test
    session_viewer_io_test
    session_viewer_window_state_test
    session_viewer_trajectory_test
    session_viewer_theme_test
    session_viewer_components_test
    startup_splash_test
    vaporview_startup_test
    APPEND PROPERTY LABELS ui
)
set_property(TEST main_window_layout_test APPEND PROPERTY LABELS main-window layout)
set_property(TEST device_config_layout_test APPEND PROPERTY LABELS main-window layout)
set_property(TEST home_overview_language_layout_test APPEND PROPERTY LABELS main-window layout)
set_property(TEST home_appearance_layout_test APPEND PROPERTY LABELS main-window layout)
set_property(TEST home_maximum_value_widths_test APPEND PROPERTY LABELS main-window layout)
set_property(TEST home_three_column_layout_test APPEND PROPERTY LABELS main-window layout)
set_property(TEST home_motion_width_layout_test APPEND PROPERTY LABELS main-window layout)
set_property(TEST input_arrow_style_test APPEND PROPERTY LABELS main-window layout)
set_property(TEST combination_navigation_page_test combination_navigation_appearance_test
    APPEND PROPERTY LABELS main-window layout)
set_property(TEST navigation_status_panel_test APPEND PROPERTY LABELS navigation-status ui layout)
set_property(TEST ui_test_mode_window_test APPEND PROPERTY LABELS main-window ui-test-mode)
set_property(TEST ui_test_navigation_coverage_test APPEND PROPERTY LABELS main-window ui-test-mode navigation)
# Four theme/scale combinations now exercise six sidebar destinations, including
# repeated simulated-device start/stop. Keep that complete coverage bounded.
set_property(TEST ui_test_navigation_coverage_test PROPERTY TIMEOUT 180)
set_property(TEST dark_epsilon_layout_test APPEND PROPERTY LABELS main-window ui-test-mode layout)
set_property(TEST main_window_session_viewer_test APPEND PROPERTY LABELS main-window session-viewer)
set_property(TEST session_viewer_io_test APPEND PROPERTY LABELS session-viewer io)
set_property(TEST session_viewer_window_state_test APPEND PROPERTY LABELS session-viewer window-state)
set_property(TEST session_viewer_trajectory_test APPEND PROPERTY LABELS session-viewer trajectory)
set_property(TEST session_viewer_theme_test APPEND PROPERTY LABELS session-viewer theme)
set_property(TEST session_export_trajectory_test APPEND PROPERTY LABELS session-viewer export trajectory)
set_property(TEST session_viewer_components_test APPEND PROPERTY LABELS session-viewer components map)

if(VAPORVIEW_ENABLE_OSGEARTH)
    set(VAPORVIEW_FAST_3D_UNIT_TESTS
        map_data_manager_test
        map_resource_manifest_test
        map_resource_download_test
        trajectory_3d_layer_test
        aircraft_3d_layer_test
        aircraft_heading_test
    )
    set_tests_properties(${VAPORVIEW_FAST_3D_UNIT_TESTS} PROPERTIES TIMEOUT 60)
    set_property(TEST ${VAPORVIEW_FAST_3D_UNIT_TESTS} PROPERTY LABELS 3d fast unit)

    set(VAPORVIEW_3D_UI_SMOKE_TESTS
        map3d_window_smoke_test
        main_window_map3d_open_test
    )
    set_tests_properties(${VAPORVIEW_3D_UI_SMOKE_TESTS} PROPERTIES
        TIMEOUT 90
        RUN_SERIAL TRUE
    )
    set_property(TEST ${VAPORVIEW_3D_UI_SMOKE_TESTS} PROPERTY LABELS 3d integration ui smoke)

    set_tests_properties(main_window_map3d_live_test PROPERTIES
        TIMEOUT 90
        RUN_SERIAL TRUE
    )
    set_property(TEST main_window_map3d_live_test PROPERTY LABELS 3d integration slow ui)

    set(VAPORVIEW_REAL_3D_TESTS
        map3d_real_data_load_test
        map3d_real_window_close_test
        main_window_map3d_real_close_test
    )
    set_tests_properties(${VAPORVIEW_REAL_3D_TESTS} PROPERTIES
        TIMEOUT 180
        RUN_SERIAL TRUE
    )
    set_property(TEST ${VAPORVIEW_REAL_3D_TESTS} PROPERTY LABELS 3d real-data slow ui)
endif()

set_tests_properties(fpga_device_session_test fpga_controller_test PROPERTIES LABELS "integration;fpga;slow" TIMEOUT 60)
# The controller suite includes real-time RAW, freshness and failed-readback waits.
set_property(TEST fpga_controller_test PROPERTY TIMEOUT 120)
set_tests_properties(vaporview_startup_test PROPERTIES LABELS "integration;ui;smoke" TIMEOUT 60)
add_dependencies(vaporview_startup_test VaporView)

# Build only the binaries used by the selected suite; helpers remain target dependencies.
add_executable(water_calibration_test water_calibration_test.cpp)
add_executable(independent_calibration_test independent_calibration_test.cpp)
add_executable(calibration_quality_test calibration_quality_test.cpp)
target_link_libraries(calibration_quality_test PRIVATE vaporview_water_calibration_core)
if(WIN32)
    target_link_libraries(calibration_quality_test PRIVATE psapi advapi32)
    vaporview_add_test(NAME calibration_filesystem_fault_test COMMAND calibration_quality_test --filesystem-faults)
    set_tests_properties(calibration_filesystem_fault_test PROPERTIES LABELS "integration;calibration;persistence;windows" TIMEOUT 90)
endif()
vaporview_add_test(NAME calibration_draft_journal_test COMMAND calibration_quality_test --journal)
set_tests_properties(calibration_draft_journal_test PROPERTIES LABELS "unit;calibration;persistence" TIMEOUT 90)
vaporview_add_test(NAME calibration_stream_stress_test COMMAND calibration_quality_test --stress)
set_tests_properties(calibration_stream_stress_test PROPERTIES LABELS "integration;calibration;fpga;stress" TIMEOUT 180)
vaporview_add_test(NAME calibration_process_recovery_test COMMAND calibration_quality_test --faults)
set_tests_properties(calibration_process_recovery_test PROPERTIES LABELS "integration;calibration;persistence" TIMEOUT 120)
vaporview_add_test(NAME calibration_capacity_roundtrip_test COMMAND calibration_quality_test --capacity 20 1)
vaporview_add_test(NAME calibration_large_file_roundtrip_test COMMAND calibration_quality_test --capacity 22 10)
vaporview_add_test(NAME calibration_large_draft_roundtrip_test COMMAND calibration_quality_test --capacity 18 10)
if(WIN32)
    vaporview_add_test(NAME calibration_memory_matrix_test COMMAND calibration_quality_test --memory-matrix)
    set_tests_properties(calibration_memory_matrix_test PROPERTIES LABELS "integration;calibration;capacity;slow" TIMEOUT 600 RUN_SERIAL TRUE)
endif()
set_tests_properties(calibration_capacity_roundtrip_test calibration_large_file_roundtrip_test calibration_large_draft_roundtrip_test
    PROPERTIES LABELS "integration;calibration;capacity;slow" TIMEOUT 300 RUN_SERIAL TRUE)
target_link_libraries(independent_calibration_test PRIVATE vaporview_water_calibration_core vaporview_fpga_device_core)
vaporview_add_test(NAME independent_calibration_test COMMAND independent_calibration_test)
set_tests_properties(independent_calibration_test PROPERTIES LABELS "fast;unit;calibration;fpga" TIMEOUT 60)
target_link_libraries(water_calibration_test PRIVATE vaporview_water_calibration_core)
vaporview_add_test(NAME water_calibration_test COMMAND water_calibration_test)
set_tests_properties(water_calibration_test PROPERTIES LABELS "fast;unit;calibration;session" TIMEOUT 60)
add_executable(water_calibration_integrity_test water_calibration_integrity_test.cpp)
target_link_libraries(water_calibration_integrity_test PRIVATE vaporview_water_calibration_core)
vaporview_add_test(NAME water_calibration_integrity_test COMMAND water_calibration_integrity_test)
set_tests_properties(water_calibration_integrity_test PROPERTIES LABELS "fast;unit;calibration;session" TIMEOUT 60)
add_executable(water_calibration_ui_test water_calibration_ui_test.cpp)
target_link_libraries(water_calibration_ui_test PRIVATE vaporview_water_calibration_ui vaporview_main_window)
add_dependencies(water_calibration_ui_test VaporViewRuntimeResources)
if(VAPORVIEW_ENABLE_OSGEARTH)
    vaporview_stage_osgearth_runtime(water_calibration_ui_test)
endif()
vaporview_add_test(NAME water_calibration_ui_test COMMAND water_calibration_ui_test --dpi-check 1.0)
vaporview_add_test(NAME water_calibration_ui_130dpi_test COMMAND water_calibration_ui_test --dpi-check 1.3)
set_tests_properties(water_calibration_ui_test water_calibration_ui_130dpi_test PROPERTIES LABELS "integration;ui;calibration" TIMEOUT 120)
set_tests_properties(water_calibration_ui_test PROPERTIES ENVIRONMENT "QT_SCREEN_SCALE_FACTORS=1;QT_ENABLE_HIGHDPI_SCALING=0")
set_tests_properties(water_calibration_ui_130dpi_test PROPERTIES ENVIRONMENT "QT_SCREEN_SCALE_FACTORS=1.3")
add_executable(water_calibration_e2e_test water_calibration_e2e_test.cpp)
target_link_libraries(water_calibration_e2e_test PRIVATE vaporview_water_calibration_ui vaporview_sky_core)
vaporview_add_test(NAME water_calibration_e2e_test COMMAND water_calibration_e2e_test)
set_tests_properties(water_calibration_e2e_test PROPERTIES LABELS "integration;ui;calibration;e2e;session" TIMEOUT 90)
add_executable(calibration_remote_fault_test calibration_remote_fault_test.cpp)
target_link_libraries(calibration_remote_fault_test PRIVATE vaporview_water_calibration_core vaporview_ground_device_core Qt6::Network)
add_dependencies(calibration_remote_fault_test VaporViewSkyCore)
vaporview_add_test(NAME calibration_remote_fault_test COMMAND calibration_remote_fault_test)
set_tests_properties(calibration_remote_fault_test PROPERTIES LABELS "integration;calibration;e2e;session;sky;tcp" TIMEOUT 90)
add_executable(water_calibration_joint_test water_calibration_joint_test.cpp)
target_link_libraries(water_calibration_joint_test PRIVATE vaporview_water_calibration_ui)
vaporview_add_test(NAME water_calibration_joint_test COMMAND water_calibration_joint_test)
set_tests_properties(water_calibration_joint_test PROPERTIES LABELS "integration;ui;calibration;e2e;session" TIMEOUT 90)

add_library(emfwc3_fake_sdk SHARED emfwc3_fake_sdk.cpp)
set_target_properties(emfwc3_fake_sdk PROPERTIES
    OUTPUT_NAME LB_Control_Library_x64
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/emfwc3_test_sdk"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/emfwc3_test_sdk")
foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set_target_properties(emfwc3_fake_sdk PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY_${config} "${CMAKE_CURRENT_BINARY_DIR}/emfwc3_test_sdk")
endforeach()
if(WIN32)
    add_custom_command(TARGET emfwc3_fake_sdk POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:emfwc3_fake_sdk> $<TARGET_FILE_DIR:emfwc3_fake_sdk>/lubonCore.dll
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:emfwc3_fake_sdk> $<TARGET_FILE_DIR:emfwc3_fake_sdk>/libusb-1.0.dll)
endif()
add_executable(emfwc3_session_test emfwc3_session_test.cpp)
target_link_libraries(emfwc3_session_test PRIVATE vaporview_ground_motion)
add_dependencies(emfwc3_session_test emfwc3_fake_sdk)
vaporview_add_test(NAME emfwc3_session_test COMMAND emfwc3_session_test $<TARGET_FILE_DIR:emfwc3_fake_sdk>)
set_tests_properties(emfwc3_session_test PROPERTIES LABELS "fast;unit;motion" TIMEOUT 45)
add_executable(emfwc3_ui_test emfwc3_ui_test.cpp)
target_link_libraries(emfwc3_ui_test PRIVATE vaporview_main_window vaporview_ground_motion)
add_dependencies(emfwc3_ui_test emfwc3_fake_sdk VaporViewRuntimeResources)
vaporview_add_test(NAME emfwc3_ui_test COMMAND emfwc3_ui_test $<TARGET_FILE_DIR:emfwc3_fake_sdk>)
set_tests_properties(emfwc3_ui_test PROPERTIES LABELS "integration;ui;motion" TIMEOUT 90)

add_executable(gateway_offline_queue_test gateway_offline_queue_test.cpp)
target_link_libraries(gateway_offline_queue_test PRIVATE vaporview_ground_gateway)
vaporview_add_test(NAME gateway_offline_queue_test COMMAND gateway_offline_queue_test)
set_tests_properties(gateway_offline_queue_test PROPERTIES LABELS "fast;unit;gateway" TIMEOUT 30)

add_executable(gateway_service_test gateway_service_test.cpp)
target_link_libraries(gateway_service_test PRIVATE vaporview_ground_gateway Qt6::Network)
vaporview_add_test(NAME gateway_service_test COMMAND gateway_service_test)
set_tests_properties(gateway_service_test PROPERTIES LABELS "integration;gateway;tcp" TIMEOUT 90 SKIP_RETURN_CODE 77)

if(Python3_Interpreter_FOUND)
    add_executable(gateway_identity_test gateway_identity_test.cpp)
    target_link_libraries(gateway_identity_test PRIVATE vaporview_ground_gateway)
    vaporview_add_test(NAME gateway_identity_test COMMAND gateway_identity_test
        "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/gateway_identity_client.py")
    set_tests_properties(gateway_identity_test PROPERTIES LABELS "integration;gateway;tcp" TIMEOUT 90)
endif()

add_executable(gateway_listener_test gateway_listener_test.cpp)
target_link_libraries(gateway_listener_test PRIVATE vaporview_ground_gateway Qt6::WebSockets Qt6::Network)
vaporview_add_test(NAME gateway_listener_test COMMAND gateway_listener_test)
set_tests_properties(gateway_listener_test PROPERTIES LABELS "integration;gateway;tcp" TIMEOUT 90 SKIP_RETURN_CODE 77)

add_executable(gateway_settings_test gateway_settings_test.cpp)
target_link_libraries(gateway_settings_test PRIVATE vaporview_main_window)
add_dependencies(gateway_settings_test VaporViewRuntimeResources)
vaporview_add_test(NAME gateway_settings_test COMMAND gateway_settings_test)
set_tests_properties(gateway_settings_test PROPERTIES LABELS "integration;gateway;ui" TIMEOUT 60)

vaporview_add_test(NAME h300_layout_test COMMAND main_window_layout_test --h300-layout-only)
set_tests_properties(h300_layout_test PROPERTIES LABELS "integration;ui")

add_executable(h300_radio_link_test h300_radio_link_test.cpp)
target_link_libraries(h300_radio_link_test PRIVATE vaporview_ground_device_core)
vaporview_add_test(NAME h300_radio_link_test COMMAND h300_radio_link_test)
set_tests_properties(h300_radio_link_test PROPERTIES LABELS "fast")

add_custom_target(VaporViewTests)
add_custom_target(VaporViewFastTests)
get_property(registered_tests DIRECTORY PROPERTY TESTS)
foreach(test IN LISTS registered_tests)
    get_property(build_target TEST ${test} PROPERTY VAPORVIEW_BUILD_TARGET)
    get_property(labels TEST ${test} PROPERTY LABELS)
    if(build_target)
        add_dependencies(VaporViewTests ${build_target})
        if("fast" IN_LIST labels)
            add_dependencies(VaporViewFastTests ${build_target})
        endif()
    endif()
    set_property(TEST ${test} APPEND PROPERTY ENVIRONMENT "VAPORVIEW_DISABLE_H300_PROBE=1")
    # Separate desktops and sandboxed settings remove the GUI serialization requirement.
    # Performance measurements also need isolation from other tests' load.
    if(WIN32 AND NOT "${test}" STREQUAL "main_window_hover_responsiveness_test"
       AND NOT "3d" IN_LIST labels AND NOT "capacity" IN_LIST labels AND NOT "performance" IN_LIST labels)
        set_property(TEST ${test} PROPERTY RUN_SERIAL FALSE)
    endif()
endforeach()
if(WIN32)
    # The WER safety guard checks production image names across all desktops.
    set_property(TEST wer_crash_helper_safe_test PROPERTY RUN_SERIAL TRUE)
    add_dependencies(VaporViewTests vaporview_test_desktop)
    add_dependencies(VaporViewFastTests vaporview_test_desktop)
endif()
