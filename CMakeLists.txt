cmake_minimum_required(VERSION 3.22.1)
project(wifi_voice_ndk LANGUAGES C CXX)

find_package(oboe REQUIRED CONFIG)

set(TP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/${ANDROID_ABI}")

add_library(opus STATIC IMPORTED)
set_target_properties(opus PROPERTIES
    IMPORTED_LOCATION "${TP_DIR}/lib/libopus.a"
    INTERFACE_INCLUDE_DIRECTORIES "${TP_DIR}/include/opus"
)

add_library(sodium STATIC IMPORTED)
set_target_properties(sodium PROPERTIES
    IMPORTED_LOCATION "${TP_DIR}/lib/libsodium.a"
    INTERFACE_INCLUDE_DIRECTORIES "${TP_DIR}/include"
)

add_library(wifi_voice SHARED
    voice_transport_aead.c
    oboe_opus_bridge.cpp
)

target_compile_features(wifi_voice PRIVATE cxx_std_17 c_std_11)
target_link_libraries(wifi_voice PRIVATE oboe::oboe opus sodium log android)
