if(CONFIG_SHIELD_ZEN_SCANNER)
  # shim for a header path used by prospector-zmk-module
  zephyr_include_directories(compat)
endif()

if(CONFIG_SHIELD_ZEN_SCANNER AND CONFIG_ZMK_DISPLAY)
  target_sources(app PRIVATE
    scanner_screen.c
    output_status.c
    # icons are shared with the dongle screen
    ../corne_epd/dongle/output_status_sym.c
    modifiers.c
    ../corne_epd/dongle/modifiers_sym.c)
endif()
