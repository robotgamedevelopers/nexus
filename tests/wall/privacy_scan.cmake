# The privacy scan (ctest privacy_unit_scan; docs/policy.md, "No command acts on a root"). Owner, 2026-11-30, after an
# AI's walk of the disk put up macOS's "access your Apple Music" prompt: "it must NEVER do this". nexus's own code
# reaches no folder macOS guards with a privacy prompt and asks for no such permission, and this fails when that
# changes:
#   - the macOS client's Info.plist declares no usage description (NS...UsageDescription), and the other apps' only
#     the ones named below, each with its reason;
#   - no target links a privacy framework (Photos, Contacts, EventKit, the media and music libraries);
#   - no source names a privacy API (Spotlight's query, the photo, contact, calendar and media libraries, the open
#     panel) or a guarded folder of the home directory (~/Music, ~/Pictures, ~/Library/Mail, ...), but the files that
#     name them to refuse them or to test that refusal.
# cmake -DROOT=<source dir> -P tests/wall/privacy_scan.cmake
# Script mode starts with every policy unset (the old behaviours: no IN_LIST, empty list elements dropped), whatever cmake
# runs it; the repo's minimum (CMakeLists.txt) makes it read the same on every version.
cmake_minimum_required(VERSION 3.28)
if(NOT ROOT)
    message(FATAL_ERROR "privacy_scan: give -DROOT=<the source directory>")
endif()
set(failures "")
# Parsing strings and comments together keeps a quoted URL from hiding the next call.
find_program(NEXUS_PYTHON3 NAMES python3 python REQUIRED)
execute_process(COMMAND "${NEXUS_PYTHON3}" -I "${CMAKE_CURRENT_LIST_DIR}/network_scan.py" "${ROOT}"
    COMMAND_ERROR_IS_FATAL ANY)
include("${CMAKE_CURRENT_LIST_DIR}/tailscale_link.cmake")

# Info.plists: the usage descriptions each may declare.
set(plists
    "cmake/Info.plist.in|"
    # iOS: the server is on the person's own network, which iOS asks to reach; the app lock (docs/ios.md, "The lock")
    # confirms the device's owner with Face ID; and the iPhone's voice (docs/voice.md) hears a prompt through the
    # microphone and turns it into text on the device, as the watch's dictation does (no file, media or contact access
    # in any).
    "cmake/ios_info.plist.in|NSLocalNetworkUsageDescription,NSFaceIDUsageDescription,NSMicrophoneUsageDescription,NSSpeechRecognitionUsageDescription"
    # watchOS: dictating a prompt to an AI (no file, media or contact access).
    "watch/app/Info.plist.in|NSMicrophoneUsageDescription")
foreach(row IN LISTS plists)
    string(REPLACE "|" ";" parts "${row}")
    list(GET parts 0 file)
    list(LENGTH parts n)
    set(allowed "")
    if(n GREATER 1)
        list(GET parts 1 allowed)
        string(REPLACE "," ";" allowed "${allowed}")
    endif()
    if(NOT EXISTS "${ROOT}/${file}")
        string(APPEND failures "\n  ${file}: missing (the scan names it)")
        continue()
    endif()
    file(READ "${ROOT}/${file}" text)
    string(REGEX MATCHALL "NS[A-Za-z]*UsageDescription" keys "${text}")
    foreach(key IN LISTS keys)
        if(NOT key IN_LIST allowed)
            string(APPEND failures "\n  ${file}: declares ${key}")
        endif()
    endforeach()
endforeach()

# Linked frameworks.
file(GLOB cmake_files "${ROOT}/CMakeLists.txt" "${ROOT}/cmake/*.cmake")
set(frameworks "-framework (Photos|PhotosUI|Contacts|ContactsUI|EventKit|EventKitUI|MediaPlayer|MediaLibrary|iTunesLibrary|MusicKit|CoreSpotlight)[\" ]")
foreach(f IN LISTS cmake_files)
    file(READ "${f}" text)
    string(REGEX MATCHALL "${frameworks}" hits "${text}")
    foreach(hit IN LISTS hits)
        file(RELATIVE_PATH rel "${ROOT}" "${f}")
        string(APPEND failures "\n  ${rel}: links ${hit}")
    endforeach()
endforeach()

# Sources: privacy APIs and guarded folders.
set(apis "NSMetadataQuery|MDQueryCreate|PHPhotoLibrary|PHAsset|CNContactStore|ABAddressBook|EKEventStore|MPMediaLibrary|MPMediaQuery|ITLibrary|MusicLibrary|NSOpenPanel|NSSavePanel|CSSearchQuery|md[f]ind")
set(folders "~/(Music|Movies|Pictures|Desktop|Documents|Downloads|Library/(Mail|Messages|Safari|Calendars|Photos|Mobile Documents))|HOME[})]*/(Music|Movies|Pictures|Desktop|Documents|Downloads)|Photos Library|AddressBook|Mobile Documents")
# The files that name them to refuse them, or to say why (the rule's three ports, the instructions, this scan).
set(exempt
    "drivers/claude/src/roots.ts" "drivers/rpc/nexus_rpc/roots.py" "tools/nova/roots.go"
    "drivers/rpc/nexus_rpc/file-access-rule.txt" "tests/wall/privacy_scan.cmake")
file(GLOB_RECURSE sources
    "${ROOT}/src/*" "${ROOT}/drivers/claude/src/*" "${ROOT}/drivers/rpc/nexus_rpc/*" "${ROOT}/tools/*"
    "${ROOT}/policy/rules/*" "${ROOT}/macos/*" "${ROOT}/watch/*" "${ROOT}/schema/*")
foreach(f IN LISTS sources)
    file(RELATIVE_PATH rel "${ROOT}" "${f}")
    # Tests may name a guarded folder or API to show it is refused (tools/sandbox's walks, the wall's tests).
    if(rel IN_LIST exempt OR rel MATCHES "(_test\\.go|\\.test\\.ts|/test_[^/]*\\.py|/tests?/|/testdata/|/node_modules/)")
        continue()
    endif()
    if(NOT rel MATCHES "\\.(c|cc|cpp|h|hpp|m|mm|swift|go|ts|js|py|star|sh|txt|json|plist|in)$")
        continue()
    endif()
    file(READ "${f}" text)
    string(REGEX MATCHALL "(${apis}|${folders})" hits "${text}")
    list(REMOVE_DUPLICATES hits)
    foreach(hit IN LISTS hits)
        string(APPEND failures "\n  ${rel}: names ${hit}")
    endforeach()
endforeach()

if(failures)
    message(FATAL_ERROR "privacy_scan: nexus must reach no folder macOS guards and ask for no privacy permission:${failures}")
endif()
message(STATUS "privacy_scan: no usage description but the named ones, no privacy framework, no privacy API or guarded folder in the sources")
