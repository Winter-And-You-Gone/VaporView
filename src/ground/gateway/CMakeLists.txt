add_library(vaporview_ground_gateway STATIC
    GatewayService.cpp
    GatewayService.h
    GatewayListener.cpp
    GatewayListener.h
    GatewayIdentity.cpp
    GatewayIdentity.h
    gateway_web.qrc
    OfflineQueue.cpp
    OfflineQueue.h
)

if(WIN32)
    target_sources(vaporview_ground_gateway PRIVATE gateway_tls.qrc)
    target_link_libraries(vaporview_ground_gateway PRIVATE crypt32)
endif()

target_include_directories(vaporview_ground_gateway PUBLIC
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/src
)

target_link_libraries(vaporview_ground_gateway PUBLIC
    vaporview_ground_device_core
    Qt6::Network
    PRIVATE Qt6::HttpServer Qt6::WebSockets
)
