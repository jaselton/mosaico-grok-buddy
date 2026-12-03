idf_component_register(SRCS "app_buddy.c"
    INCLUDE_DIRS "include"
    REQUIRES esp-gsp
    PRIV_REQUIRES log esp_timer)
include("${MOSAICO_UTILS_ROOT}/mosaico-tools/cmake/gsp_bundle.cmake")
mosaico_gsp_add_ui_bundle(${COMPONENT_LIB} "ui/main.json;ui/clock.json;ui/titanium.json;ui/dive.json;ui/calendar.json;ui/weather.json;ui/forecast.json;ui/wx24.json;ui/wxdays.json;ui/wxrain.json;ui/wxsun.json;ui/radar.json;ui/cockpit.json;ui/workout.json;ui/claude.json;ui/grok.json;ui/card.json;ui/notes.json;ui/settings.json;ui/sdisplay.json;ui/ssound.json;ui/sabout.json;ui/wifi.json;ui/wifipass.json;ui/sble.json;ui/usage.json;ui/timer.json")
