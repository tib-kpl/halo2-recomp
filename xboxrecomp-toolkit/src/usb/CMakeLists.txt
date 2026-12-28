# USB: MCPX OHCI host controllers, so a title's own XAPI can find a pad

add_library(xbox_usb STATIC
    ohci.c
    usb_gamepad.c
    usb_xblc.c
    usb_hub.c
)

target_include_directories(xbox_usb PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(xbox_usb PUBLIC platform xbox_input)
if(WIN32)
    target_link_libraries(xbox_usb PUBLIC winmm)   # usb_xblc.c: microphone
elseif(XBOXRECOMP_SDL3 AND NOT ANDROID)
    find_package(SDL3 REQUIRED CONFIG)
    target_compile_definitions(xbox_usb PRIVATE XBOXRECOMP_SDL3=1)
    target_link_libraries(xbox_usb PUBLIC SDL3::SDL3)
elseif(ANDROID)
    find_package(SDL2 REQUIRED)
    if(TARGET SDL2::SDL2)
        target_compile_definitions(xbox_usb PRIVATE XBLC_SDL2=1)
        target_link_libraries(xbox_usb PUBLIC SDL2::SDL2 aaudio)
    endif()
endif()

if(MSVC)
    target_compile_options(xbox_usb PRIVATE /W4 /O2)
else()
    target_compile_options(xbox_usb PRIVATE -Wall -Wextra -O2)
endif()
