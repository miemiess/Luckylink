# 业务层（应用）：协议、存储、业务任务、传输、控制器、调试控制台。
# 硬件只经 bsp_board 访问（components/ 下的 BSP 组件）
idf_component_register(
    SRCS "main.c"
         "protocol/ll_protocol.c"
         "storage/clip_store.c"
         "storage/event_store.c"
         "storage/inbox_store.c"
         "service/battery.c"
         "service/ble_service.c"
         "service/buttons.c"
         "service/indicators.c"
         "service/player.c"
         "service/recorder.c"
         "service/voices.c"
         "transfer/audio_transfer.c"
         "transfer/rx_transfer.c"
         "controller/app_command.c"
         "controller/app_controller.c"
         "controller/app_debug.c"
         "controller/app_family.c"
         "controller/app_media.c"
         "controller/app_ota.c"
         "controller/app_session.c"
         "controller/app_show.c"
         "controller/app_test.c"
         "console/debug_console.c"
         "test/hw_test.c"
    INCLUDE_DIRS "." "protocol" "storage" "service" "transfer" "controller" "console" "test"
    PRIV_REQUIRES bsp_board bt)

# 展示版本内置语音：main/voices/*.wav（按文件名排序）在编译时转成 IMA ADPCM 嵌入固件。
# 增删或替换 WAV 后直接 idf.py build 即可（tools/make_voices.py，Docs/展示版本.md）
idf_build_get_property(python PYTHON)
idf_build_get_property(project_dir PROJECT_DIR)
file(GLOB SHOW_VOICE_WAVS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/voices/*.wav")
list(SORT SHOW_VOICE_WAVS)
set(SHOW_VOICES_BIN "${CMAKE_CURRENT_BINARY_DIR}/show_voices.bin")
add_custom_command(
    OUTPUT "${SHOW_VOICES_BIN}"
    COMMAND "${python}" "${project_dir}/tools/make_voices.py" --out "${SHOW_VOICES_BIN}" ${SHOW_VOICE_WAVS}
    DEPENDS ${SHOW_VOICE_WAVS} "${project_dir}/tools/make_voices.py"
    COMMENT "Packing built-in voices"
    VERBATIM)
add_custom_target(show_voices DEPENDS "${SHOW_VOICES_BIN}")
add_dependencies(${COMPONENT_LIB} show_voices)
target_add_binary_data(${COMPONENT_LIB} "${SHOW_VOICES_BIN}" BINARY DEPENDS "${SHOW_VOICES_BIN}")
