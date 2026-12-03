# Hephaestion-style screens. heph_assets.h (system-font glyphs, product marks) is generated locally by
# tools/make_heph_assets.py and not versioned; without it the stub is built and the screens are left out.
if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/heph_assets.h")
    set(HEPH_SRCS "app_heph.cpp" "heph_draw.cpp" "heph_usage.cpp" "heph_weather.cpp" "heph_cards.cpp" "heph_watch.cpp")
else()
    message(WARNING "app_heph: heph_assets.h missing (run tools/make_heph_assets.py); building without these screens")
    set(HEPH_SRCS "app_heph_stub.c")
endif()
idf_component_register(SRCS ${HEPH_SRCS}
    INCLUDE_DIRS "include"
    REQUIRES esp-gsp
    PRIV_REQUIRES app_alarm app_voice app_workout espressif__cjson esp_timer log heap)
# Ported sphere code: compact one-line style and deliberately truncated labels.
target_compile_options(${COMPONENT_LIB} PRIVATE -Wno-misleading-indentation -Wno-format-truncation -Wno-stringop-truncation)
