add_library(vaporview_ground_gateway STATIC
    GatewayService.cpp
    GatewayService.h
    GatewayListener.cpp
    GatewayListener.h
    GatewayIdentity.h
    gateway_web.qrc
    OfflineQueue.cpp
    OfflineQueue.h
)

find_package(Python3 REQUIRED COMPONENTS Interpreter)
add_custom_target(VaporViewGatewayIdentity
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_SOURCE_DIR}/scripts/stage_gateway_tls.py"
        "${CMAKE_SOURCE_DIR}/.gateway-tls" "${CMAKE_BINARY_DIR}/resources/gateway-tls"
    COMMENT "Staging the offline gateway certificate and key"
    VERBATIM
)
add_dependencies(vaporview_ground_gateway VaporViewGatewayIdentity)

target_include_directories(vaporview_ground_gateway PUBLIC
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(vaporview_ground_gateway PUBLIC
    vaporview_ground_device_core
    Qt6::Network
    PRIVATE Qt6::HttpServer Qt6::WebSockets
)
