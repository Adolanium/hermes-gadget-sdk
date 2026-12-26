# Writes wifi_setup_page.hpp: the phone setup page, gzipped, which every browser reads.
set(HG_WIFI_SETUP_GZ "${CMAKE_CURRENT_BINARY_DIR}/wifi_setup.html.gz")
file(ARCHIVE_CREATE OUTPUT "${HG_WIFI_SETUP_GZ}" PATHS "${CMAKE_CURRENT_LIST_DIR}/wifi_setup.html"
     FORMAT raw COMPRESSION GZip COMPRESSION_LEVEL 9 MTIME 0)
file(READ "${HG_WIFI_SETUP_GZ}" HG_WIFI_SETUP_HEX HEX)
string(REGEX REPLACE "(..)" "0x\\1," HG_WIFI_SETUP_HEX "${HG_WIFI_SETUP_HEX}")
configure_file("${CMAKE_CURRENT_LIST_DIR}/wifi_setup_page.hpp.in" "${CMAKE_CURRENT_BINARY_DIR}/wifi_setup_page.hpp" @ONLY)
