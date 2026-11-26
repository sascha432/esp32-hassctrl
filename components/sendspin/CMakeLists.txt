# The Sendspin player for Music Assistant (docs/architecture.md section 9.6, Sendspin). Without
# CONFIG_HC_SENDSPIN the component has no sources: main and devconsole leave their calls out, so
# nothing of it (nor of the library) is in the firmware.
set(srcs "")
if(CONFIG_HC_SENDSPIN)
    list(APPEND srcs "src/sendspin.cpp")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES core formats
                       PRIV_REQUIRES audio esp_timer freertos network platform)

# The library's WebSocket server (src/esp/ws_server.cpp) fills its httpd_uri_t without the
# ws_pre_handshake_cb our web server's live socket switches on (CONFIG_HTTPD_WS_PRE_HANDSHAKE_CB_
# SUPPORT): the missing field is null, which is what the library wants; only the warning goes.
if(CONFIG_HC_SENDSPIN AND TARGET __idf_sendspin__sendspin-cpp)
    idf_component_get_property(sendspin_lib sendspin__sendspin-cpp COMPONENT_LIB)
    target_compile_options(${sendspin_lib} PRIVATE -Wno-missing-field-initializers)
endif()
