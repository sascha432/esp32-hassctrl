# Sound through the board's I2S amplifier (docs/architecture.md section 9.6). Without
# CONFIG_HC_AUDIO the component has no sources: main and devconsole leave their calls out, so
# nothing of it is in the firmware.
set(srcs "")
if(CONFIG_HC_AUDIO)
    list(APPEND srcs "src/audio.cpp" "src/sources.cpp")
    if(CONFIG_HC_UI_PLAYER)
        list(APPEND srcs "src/spectrum.cpp" "src/wav_source.cpp")
    endif()
    if(CONFIG_HC_AUDIO_SYNC)
        # the stream of Sendspin (components/sendspin), kept in step by its library
        list(APPEND srcs "src/sync_source.cpp")
    endif()
    if(CONFIG_HC_AUDIO_TOUCH_SOUND)
        list(APPEND srcs "src/click.cpp")
    endif()
    if(CONFIG_HC_AUDIO_MP3)
        # the decoder comes from idf_component.yml, only with this option
        list(APPEND srcs "src/mp3_source.cpp")
    endif()
endif()

idf_component_register(SRCS ${srcs}
                       INCLUDE_DIRS "include"
                       REQUIRES core esp_common formats
                       PRIV_REQUIRES esp_driver_i2s esp_timer freertos heap)
