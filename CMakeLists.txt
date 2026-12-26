cmake_minimum_required(VERSION 3.16)

set(EXCLUDE_COMPONENTS wifi_provisioning)

include($ENV{IDF_PATH}/tools/cmake/project.cmake)
project(radio_player)
