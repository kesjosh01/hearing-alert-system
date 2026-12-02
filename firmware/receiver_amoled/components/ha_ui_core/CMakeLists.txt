# Pure-C UI logic for the AMOLED sub receiver: presenter (alert priority, touch
# and button rules, notices), screens and the band rasteriser + generated fonts.
# No ESP-IDF API: unit-tested and previewed on the host (test/host/).
idf_component_register(SRCS "src/ha_presenter.c" "src/ha_screens.c" "src/ha_gfx.c" "src/ha_recovery.c"
                            "src/ha_font_data.c"
                       INCLUDE_DIRS "include"
                       REQUIRES ha_comm)
