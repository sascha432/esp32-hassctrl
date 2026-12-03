# The rendering benchmark's boot (docs/benchmark.md): `bench start` restarts into it, the screens
# run on the sample backend with the benchmark dashboard built in. Without CONFIG_HC_BENCH (off in
# every board, `tools/build.py <board> --bench` turns it on) the component has no sources: main
# leaves its calls out, ui leaves out the scenes and sample_backend its sources, so nothing of the
# benchmark is in the firmware. LVGL and esp_lvgl_port come from idf_component.yml.
set(srcs "")
set(embed "")
if(CONFIG_HC_BENCH)
    list(APPEND srcs "src/bench_mode.cpp")
    # the benchmark dashboard and the version of its data
    list(APPEND embed "${PROJECT_DIR}/bench/dashboard/hass.yaml" "${PROJECT_DIR}/bench/VERSION")
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES ui
                       PRIV_REQUIRES board config console esp_app_format esp_system esp_timer memory platform sample_backend uidebug
                       EMBED_TXTFILES ${embed})
