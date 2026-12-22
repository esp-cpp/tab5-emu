# The Tab5 Emu updater, for Tabs still on the older partition table (ota_0
# 14M, this app in a 1M ota_1): there an update reboots into it (the
# emulator's test control ENTER_UPDATER request); it takes the new emulator
# image over the USB link (espp OTA service), writes ota_0 and boots it. With
# nothing to do it boots the emulator again after a while. See tools/emulink.
#
# The current partition table has two emulator slots instead, and the
# emulator takes updates itself (DevLink's OTA service): the build no longer
# flashes this app. It stays for the Tabs that have it, until they move to
# the new table (a serial flash: idf.py flash, or the web console's Full
# flash), and builds against their table, partitions-old.csv.
cmake_minimum_required(VERSION 3.20)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)

set(COMPONENTS main esptool_py CACHE STRING "List of components to include" FORCE)

project(tab5-emu-updater)

set(CMAKE_CXX_STANDARD 23)
