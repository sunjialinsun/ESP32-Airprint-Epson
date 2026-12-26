# Printer drivers (printer_driver.h): one source file per printer family.
# This Epson L3151 build contains only the L3150 series ESC/P-R driver.
idf_component_register(SRCS "printers.c" "epson_escpr.c"
                       INCLUDE_DIRS "include"
                       REQUIRES airprint)
