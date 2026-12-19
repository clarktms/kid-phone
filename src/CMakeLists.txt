# APP_HW_ADAPTER is set by scripts/select_target.py before CMake runs.
# 1 is the VoIP adapter image (no spoken-prompt clips, no kid-phone main).
if("$ENV{APP_HW_ADAPTER}" STREQUAL "1")
  set(APP_HW_ADAPTER 1)
else()
  set(APP_HW_ADAPTER 0)
endif()

FILE(GLOB_RECURSE app_sources ${CMAKE_SOURCE_DIR}/src/*.c)
if(APP_HW_ADAPTER)
  list(FILTER app_sources EXCLUDE REGEX "/main\\.c$")
else()
  list(FILTER app_sources EXCLUDE REGEX "/adapter_")
endif()

# setup_page.html is the phone's setup web page; voice.js is the Twilio
# Function source, uploaded to the parent's account during provisioning
# (one source of truth: twilio/voice.js). prompts/*.pcm are the spoken
# prompts (16 kHz mono s16le, made by scripts/gen_prompts.py), see prompts.c.
# The adapter image leaves them out: two OTA slots have to fit in 8 MB.
# twilio/no_answer*.wav are the same voices for Twilio to play on the call
# (8 kHz mu-law), uploaded as Serverless Assets during provisioning.
# Both lists must match board_build.embed_* in platformio.ini for this env.
set(APP_EMBED_TXT "setup_page.html" "log_page.html" "hwtest_page.html"
                  "${CMAKE_SOURCE_DIR}/twilio/voice.js")
set(APP_EMBED_BIN "${CMAKE_SOURCE_DIR}/twilio/no_answer.wav"
                  "${CMAKE_SOURCE_DIR}/twilio/no_answer_ca.wav"
                  "${CMAKE_SOURCE_DIR}/twilio/no_answer_es.wav")
if(APP_HW_ADAPTER)
  list(APPEND APP_EMBED_BIN
       "prompts/approve.pcm" "prompts/approve_ca.pcm" "prompts/approve_es.pcm")
endif()
if(NOT APP_HW_ADAPTER)
  list(APPEND APP_EMBED_BIN
       "prompts/approve.pcm" "prompts/approve_ca.pcm" "prompts/approve_es.pcm"
       "prompts/time_up.pcm" "prompts/unavailable.pcm" "prompts/no_answer.pcm"
       "prompts/no_wifi.pcm" "prompts/not_ready.pcm" "prompts/cant_call.pcm"
       "prompts/sleep_time.pcm" "prompts/secret_start.pcm" "prompts/secret_sent.pcm"
       "prompts/time_up_ca.pcm" "prompts/unavailable_ca.pcm" "prompts/no_answer_ca.pcm"
       "prompts/no_wifi_ca.pcm" "prompts/not_ready_ca.pcm" "prompts/cant_call_ca.pcm"
       "prompts/sleep_time_ca.pcm" "prompts/secret_start_ca.pcm" "prompts/secret_sent_ca.pcm"
       "prompts/time_up_es.pcm" "prompts/unavailable_es.pcm" "prompts/no_answer_es.pcm"
       "prompts/no_wifi_es.pcm" "prompts/not_ready_es.pcm" "prompts/cant_call_es.pcm"
       "prompts/sleep_time_es.pcm" "prompts/secret_start_es.pcm" "prompts/secret_sent_es.pcm")
endif()

idf_component_register(SRCS ${app_sources}
                       INCLUDE_DIRS "."
                       EMBED_TXTFILES ${APP_EMBED_TXT}
                       EMBED_FILES ${APP_EMBED_BIN}
                       REQUIRES usb esp_timer driver esp_driver_i2s g711 resampler
                                esp_wifi esp_netif esp_event nvs_flash lwip mbedtls
                                esp_http_client esp_http_server json esp_driver_uart esp_app_format esp-tls
                                esp_partition heap app_update spi_flash)

if(APP_HW_ADAPTER)
  target_compile_definitions(${COMPONENT_LIB} PUBLIC APP_HW_ADAPTER=1)
endif()

# Capture the panic frame into RTC memory before the IDF handler reboots.
target_link_libraries(${COMPONENT_LIB} INTERFACE
                      "-Wl,--wrap=esp_panic_handler"
                      "-Wl,--wrap=esp_task_wdt_reset"
                      "-Wl,--wrap=esp_task_wdt_add"
                      "-Wl,--wrap=esp_task_wdt_delete")
