# The AirPlay receiver (AirPlay 1, RAOP; docs/architecture.md section 9.6, AirPlay). Without
# CONFIG_HC_AIRPLAY the component has no sources: main and devconsole leave their calls out, so
# nothing of it is in the firmware. protocol.cpp and clock.cpp are pure (host/tests/airplay_test.cpp).
set(srcs "")
if(CONFIG_HC_AIRPLAY)
    list(APPEND srcs "src/airplay.cpp" "src/clock.cpp" "src/crypto.cpp" "src/dacp.cpp" "src/protocol.cpp"
                     "src/stream.cpp")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES formats
                       PRIV_REQUIRES audio esp_timer freertos heap lwip mbedtls network platform)
