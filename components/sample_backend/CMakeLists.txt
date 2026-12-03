# Sample data instead of the network and Home Assistant (hc/sample/stub_backend.hpp): the Windows
# version of the UI runs on it (host/sim builds these files itself), the firmware in benchmark mode
# (docs/benchmark.md), so only with CONFIG_HC_BENCH: without it the component has no sources.
# LVGL comes through ui, whose manifest makes it public.
set(srcs "")
if(CONFIG_HC_BENCH)
    list(APPEND srcs "src/stub_backend.cpp" "src/sample_hass.cpp")
endif()
idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES ui config core player)
