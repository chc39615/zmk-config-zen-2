if(CONFIG_SHIELD_CORNE_EPD_SCANNER)
  # shim for a header path used by prospector-zmk-module
  zephyr_include_directories(compat)
endif()

if(CONFIG_SHIELD_CORNE_EPD_SCANNER AND CONFIG_ZMK_DISPLAY)
  target_sources(app PRIVATE
    scanner_screen.c
    output_status.c
    output_status_sym.c
    modifiers.c
    modifiers_sym.c)
endif()
