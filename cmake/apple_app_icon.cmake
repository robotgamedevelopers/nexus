# The app icon of the iOS, iPadOS and watchOS apps as their systems and the App Store want it: actool, Xcode's own asset
# compiler (already here wherever these apps build), compiles docs/icon/apple/Assets.xcassets (the single 1024 px
# AppIcon, made by tools/app-icon.py from docs/icon/nexus.svg) into the bundle's Assets.car, which the bundle's
# Info.plist names by CFBundleIconName (cmake/ios_info.plist.in, watch/app/Info.plist.in). A step after the link, added
# before the bundle is signed, so the signature seals it; the catalog's files are the link's dependencies, so a new icon
# relinks the app and both steps run again.
#
#   nexus_app_icon(<target> <actool platform> <target device>...)
function(nexus_app_icon target platform)
    set(devices)
    foreach(device IN LISTS ARGN)
        list(APPEND devices --target-device ${device})
    endforeach()
    file(GLOB_RECURSE catalog CONFIGURE_DEPENDS "${PROJECT_SOURCE_DIR}/docs/icon/apple/Assets.xcassets/*")
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${catalog})
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND xcrun actool --compile $<TARGET_BUNDLE_DIR:${target}> --platform ${platform}
            --minimum-deployment-target ${CMAKE_OSX_DEPLOYMENT_TARGET} ${devices} --app-icon AppIcon
            --output-partial-info-plist ${CMAKE_CURRENT_BINARY_DIR}/${target}_app_icon.plist
            --errors --warnings --output-format human-readable-text
            ${PROJECT_SOURCE_DIR}/docs/icon/apple/Assets.xcassets
        COMMENT "Compiling the app icon into ${target}'s Assets.car" VERBATIM)
endfunction()
