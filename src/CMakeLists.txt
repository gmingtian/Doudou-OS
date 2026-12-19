idf_component_register(SRCS "recent.c" "radio.c" "radio_http.c" "network.c" "transfer.c" "transfer_files.c" "files.c" "swap.c" "catalog.c" "ebook.c" "update.c" "player.c" "board.cpp" "recorder.cpp" "level.cpp" "toolbox.c" "text_layout.c" "notes.c" "playlist.c" "locale_ui.c" "remote.c" "interface.cpp" "dac.c" "lifeme.c" "wav.c" "track.c" "formats.c" "search.c" "duration.c" "storage.c" "usb_format.c" "uac1.c" INCLUDE_DIRS "." EMBED_TXTFILES "transfer.html" REQUIRES esp_http_client mbedtls esp_timer esp_driver_rmt app_update esp_http_server esp_wifi esp_netif esp_event lwip usb driver fatfs sdmmc nvs_flash)

# Leave room on the 4 KiB media worker stack for the queue item and FAT/SD calls.
if(CMAKE_C_COMPILER_ID STREQUAL "GNU")
    set_source_files_properties(duration.c PROPERTIES COMPILE_OPTIONS "-Werror=frame-larger-than=1024")
endif()
