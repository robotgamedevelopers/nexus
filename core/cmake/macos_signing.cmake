# Code signing for nexus core on macOS (docs/builds.md "One program" and "The privacy grant"):
# picks an Apple Development identity if accessible, else creates or reuses a persistent 10-year local self-signed
# identity ("Nexus Local Signer") in NEXUS_LOCAL_SIGN_DIR/macos-signing.keychain-db so macOS privacy (TCC) grants
# persist across rebuilds instead of failing on cdhash changes after ad-hoc signing; CI runs (CI or GITHUB_ACTIONS)
# sign ad hoc under "auto".

set(NEXUS_MAC_SIGN_IDENTITY "auto" CACHE STRING
    "Code-signing identity for nexus core on macOS: auto (Apple Development or persistent local signer), - (ad hoc), or a name")
set(NEXUS_SIGN_ID "com.robotgamedevelopers.nexus" CACHE STRING
    "Signing identifier for nexus core on macOS: macOS privacy grants follow it")
set(NEXUS_LOCAL_SIGN_DIR "" CACHE PATH
    "Directory for the persistent local signing keychain (default: $HOME/.nexus/signing, fallback build/.nexus-signing)")
set(NEXUS_MAC_SIGN_KEYCHAIN "" CACHE FILEPATH
    "Optional keychain path passed via --keychain when signing nexus core on macOS")
option(NEXUS_MAC_SIGN_TRY_APPLE_DEV "Try Apple Development identities before falling back to persistent local signer" ON)

set(NEXUS_MAC_SIGN "-")
set(NEXUS_MAC_SIGN_TEAM "")
set(NEXUS_MAC_SIGN_NAME "ad hoc")
set(NEXUS_SIGN_REQUIREMENT "")

function(_nexus_core_trial_codesign identity keychain requirement_var out_team out_ok out_err)
    set(trial "${CMAKE_BINARY_DIR}/nexus-core-sign-trial-${CMAKE_CURRENT_LIST_LINE}")
    file(COPY_FILE /usr/bin/true "${trial}")
    set(cmd /usr/bin/codesign --force --sign "${identity}" --identifier "${NEXUS_SIGN_ID}" --timestamp=none)
    if(NOT "${keychain}" STREQUAL "")
        list(APPEND cmd --keychain "${keychain}")
    endif()
    set(req "${${requirement_var}}")
    if(NOT "${req}" STREQUAL "")
        list(APPEND cmd "-r=${req}")
    endif()
    list(APPEND cmd "${trial}")
    execute_process(COMMAND ${cmd} RESULT_VARIABLE signed OUTPUT_VARIABLE out ERROR_VARIABLE err TIMEOUT 60)
    set(team "")
    if(signed EQUAL 0)
        execute_process(COMMAND /usr/bin/codesign -dv "${trial}" ERROR_VARIABLE shown OUTPUT_QUIET TIMEOUT 30)
        if(shown MATCHES "TeamIdentifier=([A-Z0-9]+)")
            set(team "${CMAKE_MATCH_1}")
        endif()
        if(NOT "${req}" STREQUAL "")
            string(REGEX REPLACE "^designated => " "" verify_req "${req}")
            execute_process(COMMAND /usr/bin/codesign --verify -R "=${verify_req}" "${trial}"
                RESULT_VARIABLE vcode OUTPUT_QUIET ERROR_VARIABLE verr TIMEOUT 30)
            if(NOT vcode EQUAL 0)
                set(signed ${vcode})
                set(err "${verr}")
            endif()
        endif()
    endif()
    file(REMOVE "${trial}")
    if(NOT signed EQUAL 0)
        string(STRIP "${err}" err)
        string(REGEX REPLACE ".*\n" "" err "${err}")
        string(REGEX REPLACE "^.*: " "" err "${err}")
        if("${err}" STREQUAL "")
            set(err "codesign failed (${signed})")
        endif()
        set(${out_ok} FALSE PARENT_SCOPE)
        set(${out_err} "${err}" PARENT_SCOPE)
    else()
        set(${out_team} "${team}" PARENT_SCOPE)
        set(${out_ok} TRUE PARENT_SCOPE)
        set(${out_err} "" PARENT_SCOPE)
    endif()
endfunction()

function(_nexus_core_probe_sign_dir candidate out_selected)
    execute_process(COMMAND /bin/sh -c [=[
d="$1"
if [ -e "$d/macos-signing.keychain-db" ] || [ -L "$d/macos-signing.keychain-db" ] \
   || [ -e "$d/pass" ] || [ -L "$d/pass" ] \
   || [ -e "$d/cert-sha1" ] || [ -L "$d/cert-sha1" ]; then
    exit 0
fi
mkdir -p -m 700 "$d" && chmod 700 "$d" && touch "$d/.probe" && rm -f "$d/.probe"
]=] -- "${candidate}" RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET TIMEOUT 15)
    if(rc EQUAL 0)
        set(${out_selected} "${candidate}" PARENT_SCOPE)
    else()
        set(${out_selected} "" PARENT_SCOPE)
    endif()
endfunction()

function(_nexus_core_setup_local_signer out_hash out_keychain out_ok out_err)
    set(candidates "")
    if(NOT "${NEXUS_LOCAL_SIGN_DIR}" STREQUAL "")
        list(APPEND candidates "${NEXUS_LOCAL_SIGN_DIR}")
    elseif(DEFINED ENV{HOME} AND NOT "$ENV{HOME}" STREQUAL "")
        list(APPEND candidates "$ENV{HOME}/.nexus/signing")
    endif()
    list(APPEND candidates "${CMAKE_BINARY_DIR}/.nexus-signing")

    set(sign_dir "")
    foreach(candidate IN LISTS candidates)
        _nexus_core_probe_sign_dir("${candidate}" sign_dir)
        if(NOT "${sign_dir}" STREQUAL "")
            break()
        endif()
    endforeach()
    if("${sign_dir}" STREQUAL "")
        set(${out_ok} FALSE PARENT_SCOPE)
        set(${out_err} "no writable directory for local signing keychain" PARENT_SCOPE)
        return()
    endif()

    set(helper_script [=[
set -eu
sign_dir="$1"
kc="$sign_dir/macos-signing.keychain-db"
pf="$sign_dir/pass"
fp="$sign_dir/cert-sha1"
lock="$sign_dir/.init.lock"
tmp=""
have_lock=0
cleanup() {
    [ -n "$tmp" ] && rm -rf "$tmp" || true
    if [ "$have_lock" = 1 ]; then
        rmdir "$lock" 2>/dev/null || true
    fi
}
trap cleanup EXIT

has_existing() {
    [ -e "$kc" ] || [ -L "$kc" ] || [ -e "$pf" ] || [ -L "$pf" ] || [ -e "$fp" ] || [ -L "$fp" ]
}

mkdir -p -m 700 "$sign_dir"

max_tries="${NEXUS_LOCAL_SIGN_LOCK_RETRIES:-100}"
case "$max_tries" in
    ''|*[!0-9]*) max_tries=100 ;;
esac
[ "$max_tries" -lt 1 ] && max_tries=1

i=0
while ! mkdir "$lock" 2>/dev/null; do
    i=$((i + 1))
    if [ "$i" -ge "$max_tries" ]; then
        echo "timed out waiting for signing keychain lock" >&2
        exit 1
    fi
    sleep 0.05
done
have_lock=1

if has_existing; then
    if [ ! -f "$kc" ] || [ ! -f "$pf" ]; then
        echo "partial local signing initialization in $sign_dir; preserving existing files" >&2
        exit 1
    fi
    pw=$(cat "$pf" 2>/dev/null | tr -d '\r\n') || {
        echo "failed to read existing local signing passphrase at $pf; preserving existing files" >&2
        exit 1
    }
    if [ -z "$pw" ]; then
        echo "empty local signing passphrase at $pf; preserving existing files" >&2
        exit 1
    fi
    cert_hash=$(/usr/bin/security find-certificate -a -Z -c "Nexus Local Signer" "$kc" 2>/dev/null | \
        sed -n 's/^SHA-1 hash: \([0-9A-Fa-f]*\).*/\1/p' | head -n 1 | tr 'A-F' 'a-f')
    if [ -z "$cert_hash" ]; then
        echo "could not locate Nexus Local Signer certificate in $kc; preserving existing files" >&2
        exit 1
    fi
    if [ -e "$fp" ] || [ -L "$fp" ]; then
        if [ ! -f "$fp" ]; then
            echo "invalid local signing fingerprint path $fp; preserving existing files" >&2
            exit 1
        fi
        expected_hash=$(cat "$fp" 2>/dev/null | tr -d '\r\n[:space:]' | tr 'A-F' 'a-f') || {
            echo "failed to read existing local signing fingerprint at $fp; preserving existing files" >&2
            exit 1
        }
        if [ -z "$expected_hash" ] || [ "$expected_hash" != "$cert_hash" ]; then
            echo "local signing fingerprint mismatch at $fp; preserving existing files" >&2
            exit 1
        fi
    fi
    if ! /usr/bin/security unlock-keychain -p "$pw" "$kc"; then
        echo "failed to unlock existing local signing keychain $kc; preserving existing files" >&2
        exit 1
    fi
else
    tmp=$(mktemp -d "$sign_dir/.tmp.XXXXXX")
    chmod 700 "$tmp"

    pw=$(/usr/bin/openssl rand -hex 24 | tr -d '\r\n')
    printf '%s' "$pw" > "$tmp/pass"
    chmod 600 "$tmp/pass"

    cat > "$tmp/ext.cnf" << 'CNF'
[req]
distinguished_name = dn
x509_extensions = v3_codesign
prompt = no
[dn]
CN = Nexus Local Signer
[v3_codesign]
basicConstraints = critical,CA:FALSE
keyUsage = critical,digitalSignature
extendedKeyUsage = critical,codeSigning
subjectKeyIdentifier = hash
CNF
    /usr/bin/openssl req -x509 -newkey rsa:2048 -nodes -keyout "$tmp/key.pem" -out "$tmp/cert.pem" \
        -days 3650 -sha256 -config "$tmp/ext.cnf" 2>/dev/null
    /usr/bin/openssl pkcs12 -export -inkey "$tmp/key.pem" -in "$tmp/cert.pem" -out "$tmp/signer.p12" \
        -passout "pass:$pw"

    staged_kc="$tmp/macos-signing.keychain-db"
    /usr/bin/security create-keychain -p "$pw" "$staged_kc"
    /usr/bin/security set-keychain-settings "$staged_kc"
    /usr/bin/security unlock-keychain -p "$pw" "$staged_kc"
    /usr/bin/security import "$tmp/signer.p12" -k "$staged_kc" -P "$pw" -T /usr/bin/codesign >/dev/null
    /usr/bin/security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$pw" "$staged_kc" >/dev/null

    cert_hash=$(/usr/bin/security find-certificate -a -Z -c "Nexus Local Signer" "$staged_kc" | \
        sed -n 's/^SHA-1 hash: \([0-9A-Fa-f]*\).*/\1/p' | head -n 1 | tr 'A-F' 'a-f')
    if [ -z "$cert_hash" ]; then
        echo "could not locate Nexus Local Signer certificate hash" >&2
        exit 1
    fi
    printf '%s\n' "$cert_hash" > "$tmp/cert-sha1"
    chmod 600 "$tmp/cert-sha1"

    if has_existing; then
        echo "signing files appeared in $sign_dir during initialization; preserving existing files" >&2
        exit 1
    fi
    mv "$staged_kc" "$kc"
    mv "$tmp/cert-sha1" "$fp"
    mv "$tmp/pass" "$pf"
    rm -rf "$tmp"
    tmp=""
    /usr/bin/security unlock-keychain -p "$pw" "$kc"
fi

printf '%s\n' "$cert_hash"
]=])

    execute_process(COMMAND /bin/sh -c "${helper_script}" -- "${sign_dir}"
        RESULT_VARIABLE kc_rc OUTPUT_VARIABLE kc_out ERROR_VARIABLE kc_err TIMEOUT 60)
    if(NOT kc_rc EQUAL 0)
        string(STRIP "${kc_err}" kc_err)
        set(${out_ok} FALSE PARENT_SCOPE)
        set(${out_err} "${kc_err}" PARENT_SCOPE)
        return()
    endif()
    string(STRIP "${kc_out}" cert_hash)
    set(kc_path "${sign_dir}/macos-signing.keychain-db")
    set(local_req "designated => identifier \"${NEXUS_SIGN_ID}\" and certificate root = H\"${cert_hash}\"")
    set(local_team "")
    set(trial_ok FALSE)
    set(trial_err "")
    _nexus_core_trial_codesign("${cert_hash}" "${kc_path}" local_req local_team trial_ok trial_err)
    if(NOT trial_ok)
        set(${out_ok} FALSE PARENT_SCOPE)
        set(${out_err} "${trial_err}" PARENT_SCOPE)
        return()
    endif()
    set(${out_hash} "${cert_hash}" PARENT_SCOPE)
    set(${out_keychain} "${kc_path}" PARENT_SCOPE)
    set(${out_ok} TRUE PARENT_SCOPE)
    set(${out_err} "" PARENT_SCOPE)
endfunction()

if(NEXUS_MAC_SIGN_IDENTITY STREQUAL "" OR NEXUS_MAC_SIGN_IDENTITY STREQUAL "auto")
    if(DEFINED ENV{CI} OR DEFINED ENV{GITHUB_ACTIONS})
        message(STATUS "nexus core: signing ad hoc (a CI run; NEXUS_MAC_SIGN_IDENTITY=auto)")
    else()
        set(apple_candidate "-")
        set(apple_name "")
        if(NEXUS_MAC_SIGN_TRY_APPLE_DEV)
            execute_process(COMMAND /usr/bin/security find-identity -v -p codesigning
                OUTPUT_VARIABLE identities ERROR_QUIET TIMEOUT 30)
            string(REGEX MATCHALL "[0-9A-F]+ \"Apple Development: [^\"]+\"" found "${identities}")
            if(found)
                set(names "")
                foreach(line IN LISTS found)
                    string(REGEX REPLACE "^[0-9A-F]+ \"(.*)\"$" "\\1" name "${line}")
                    list(APPEND names "${name}")
                endforeach()
                list(SORT names COMPARE STRING)
                list(GET names 0 apple_name)
                foreach(line IN LISTS found)
                    string(REGEX REPLACE "^([0-9A-F]+) \"(.*)\"$" "\\1;\\2" parts "${line}")
                    list(GET parts 1 name)
                    if(name STREQUAL apple_name)
                        list(GET parts 0 apple_candidate)
                        break()
                    endif()
                endforeach()
            endif()
        endif()

        set(signed_ready FALSE)
        if(NOT apple_candidate STREQUAL "-")
            set(empty_req "")
            set(trial_team "")
            set(trial_ok FALSE)
            set(trial_err "")
            _nexus_core_trial_codesign("${apple_candidate}" "" empty_req trial_team trial_ok trial_err)
            if(trial_ok AND NOT trial_team STREQUAL "")
                set(NEXUS_MAC_SIGN "${apple_candidate}")
                set(NEXUS_MAC_SIGN_TEAM "${trial_team}")
                set(NEXUS_MAC_SIGN_NAME "${apple_name}")
                set(NEXUS_SIGN_REQUIREMENT "designated => identifier \"${NEXUS_SIGN_ID}\" and anchor apple generic and certificate leaf[subject.OU] = \"${NEXUS_MAC_SIGN_TEAM}\"")
                set(signed_ready TRUE)
                message(STATUS "nexus core: signing with \"${NEXUS_MAC_SIGN_NAME}\" (team ${NEXUS_MAC_SIGN_TEAM})")
            else()
                message(STATUS "nexus core: \"${apple_name}\" cannot sign here (${trial_err}); trying persistent local signer")
            endif()
        endif()

        if(NOT signed_ready)
            set(local_hash "")
            set(local_kc "")
            set(local_ok FALSE)
            set(local_err "")
            _nexus_core_setup_local_signer(local_hash local_kc local_ok local_err)
            if(local_ok)
                set(NEXUS_MAC_SIGN "${local_hash}")
                set(NEXUS_MAC_SIGN_KEYCHAIN "${local_kc}")
                set(NEXUS_MAC_SIGN_NAME "Nexus Local Signer")
                set(NEXUS_SIGN_REQUIREMENT "designated => identifier \"${NEXUS_SIGN_ID}\" and certificate root = H\"${local_hash}\"")
                message(STATUS "nexus core: signing with persistent local signer (${local_hash}, keychain ${local_kc})")
            else()
                message(WARNING "nexus core: persistent local signing unavailable (${local_err}); signing ad hoc")
                set(NEXUS_MAC_SIGN "-")
                set(NEXUS_MAC_SIGN_KEYCHAIN "")
                set(NEXUS_MAC_SIGN_TEAM "")
                set(NEXUS_MAC_SIGN_NAME "ad hoc")
                set(NEXUS_SIGN_REQUIREMENT "")
            endif()
        endif()
    endif()
elseif(NEXUS_MAC_SIGN_IDENTITY STREQUAL "-")
    message(STATUS "nexus core: signing ad hoc (NEXUS_MAC_SIGN_IDENTITY=-)")
else()
    set(empty_req "")
    set(trial_team "")
    set(trial_ok FALSE)
    set(trial_err "")
    _nexus_core_trial_codesign("${NEXUS_MAC_SIGN_IDENTITY}" "${NEXUS_MAC_SIGN_KEYCHAIN}" empty_req trial_team trial_ok trial_err)
    if(NOT trial_ok)
        message(FATAL_ERROR "nexus core: NEXUS_MAC_SIGN_IDENTITY \"${NEXUS_MAC_SIGN_IDENTITY}\" cannot sign here (${trial_err})")
    endif()
    set(NEXUS_MAC_SIGN "${NEXUS_MAC_SIGN_IDENTITY}")
    set(NEXUS_MAC_SIGN_NAME "${NEXUS_MAC_SIGN_IDENTITY}")
    if(NOT trial_team STREQUAL "")
        set(NEXUS_MAC_SIGN_TEAM "${trial_team}")
        set(NEXUS_SIGN_REQUIREMENT "designated => identifier \"${NEXUS_SIGN_ID}\" and anchor apple generic and certificate leaf[subject.OU] = \"${NEXUS_MAC_SIGN_TEAM}\"")
    else()
        set(NEXUS_SIGN_REQUIREMENT "designated => identifier \"${NEXUS_SIGN_ID}\" and certificate root = H\"${NEXUS_MAC_SIGN}\"")
    endif()
endif()

# A build signed by an Apple team has the hardened runtime and library validation, as v1's (v1.0.80
# cmake/package_client_module.cmake): only Apple's code and the team's own is loaded, and no DYLD_ variable is heard.
# Without a team there is nothing to hold a library to. Never an entitlement that takes either back.
set(NEXUS_SIGN_OPTIONS "")
if(NOT NEXUS_MAC_SIGN_TEAM STREQUAL "")
    set(NEXUS_SIGN_OPTIONS --options runtime,library)
endif()

# A signed bundle's files go in before its signature, in its link step: nexus_core_bundle_resources(<target> <location>
# <file>...) copies the files into <bundle>/Contents/<location> as a PRE_LINK step of <target>, and names them in its
# LINK_DEPENDS, so a changed file relinks the program and the signing that follows its link (nexus_core_sign_bundle,
# nexus_core_sign_program) seals the new file. A file listed as a MACOSX_PACKAGE_LOCATION source instead is copied by a
# step of its own that Unix Makefiles runs beside the link: under a parallel make the signing then hashed a file still
# being copied ("a sealed resource is missing or invalid"), so a signed bundle with such a source is refused at
# configure time (_nexus_core_refuse_packaged_sources below).
function(nexus_core_bundle_resources target location)
    set(files "")
    foreach(file IN LISTS ARGN)
        get_filename_component(file "${file}" ABSOLUTE BASE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
        list(APPEND files "${file}")
    endforeach()
    if(files STREQUAL "")
        return()
    endif()
    set(dest "$<TARGET_BUNDLE_CONTENT_DIR:${target}>/${location}")
    add_custom_command(TARGET ${target} PRE_LINK
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${dest}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${files} "${dest}"
        VERBATIM)
    set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${files})
endfunction()

function(_nexus_core_refuse_packaged_sources target)
    get_target_property(sources ${target} SOURCES)
    get_target_property(source_dir ${target} SOURCE_DIR)
    foreach(source IN LISTS sources)
        if(source MATCHES "\\$<")
            continue()
        endif()
        if(NOT IS_ABSOLUTE "${source}")
            set(source "${source_dir}/${source}")
        endif()
        get_source_file_property(location "${source}" TARGET_DIRECTORY ${target} MACOSX_PACKAGE_LOCATION)
        if(NOT location STREQUAL "NOTFOUND")
            message(FATAL_ERROR "nexus core: ${source} is a MACOSX_PACKAGE_LOCATION source of the signed bundle "
                "${target}: a parallel build copies it beside the link and its signing. Copy it with "
                "nexus_core_bundle_resources(${target} ${location} <file>) (core/cmake/macos_signing.cmake).")
        endif()
    endforeach()
endfunction()

# Checked once the whole tree is read, so a source added after the signing call is checked as well. A deferred call's
# arguments are read when it runs, where ${target} is gone: EVAL writes the name in now.
function(_nexus_core_check_signed_bundle target)
    if(NOT TARGET ${target})
        # Script mode (tests/behaviour/v1-parity/row-70 drives these functions with no targets): nothing to check.
        return()
    endif()
    get_target_property(bundle ${target} MACOSX_BUNDLE)
    if(bundle)
        cmake_language(EVAL CODE
            "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL _nexus_core_refuse_packaged_sources [[${target}]])")
    endif()
endfunction()

# The command that signs one file as the programs are signed, for a program another compiler builds (Go): run it as the
# last COMMAND of the rule that makes the file.
function(nexus_core_sign_file_command out file)
    set(command /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" ${NEXUS_SIGN_OPTIONS})
    if(NOT NEXUS_MAC_SIGN STREQUAL "-")
        if(NOT "${NEXUS_MAC_SIGN_KEYCHAIN}" STREQUAL "")
            list(APPEND command --keychain "${NEXUS_MAC_SIGN_KEYCHAIN}")
        endif()
        list(APPEND command "-r=${NEXUS_SIGN_REQUIREMENT}")
    endif()
    list(APPEND command --identifier "${NEXUS_SIGN_ID}" --timestamp=none "${file}")
    set(${out} "${command}" PARENT_SCOPE)
endfunction()

function(nexus_core_sign_program target)
    _nexus_core_check_signed_bundle(${target})
    if(NEXUS_MAC_SIGN STREQUAL "-")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign - --identifier "${NEXUS_SIGN_ID}" --timestamp=none
                "$<TARGET_FILE:${target}>"
            VERBATIM)
    else()
        set(kc_args)
        if(NOT "${NEXUS_MAC_SIGN_KEYCHAIN}" STREQUAL "")
            set(kc_args --keychain "${NEXUS_MAC_SIGN_KEYCHAIN}")
        endif()
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" ${kc_args} ${NEXUS_SIGN_OPTIONS} --identifier "${NEXUS_SIGN_ID}"
                --timestamp=none "-r=${NEXUS_SIGN_REQUIREMENT}" "$<TARGET_FILE:${target}>"
            VERBATIM)
    endif()
endfunction()

function(nexus_core_sign_bundle target)
    _nexus_core_check_signed_bundle(${target})
    if(NEXUS_MAC_SIGN STREQUAL "-")
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign - --identifier "${NEXUS_SIGN_ID}" --timestamp=none
                "$<TARGET_BUNDLE_DIR:${target}>"
            VERBATIM)
    else()
        set(kc_args)
        if(NOT "${NEXUS_MAC_SIGN_KEYCHAIN}" STREQUAL "")
            set(kc_args --keychain "${NEXUS_MAC_SIGN_KEYCHAIN}")
        endif()
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" ${kc_args} ${NEXUS_SIGN_OPTIONS} --identifier "${NEXUS_SIGN_ID}"
                --timestamp=none "-r=${NEXUS_SIGN_REQUIREMENT}" "$<TARGET_BUNDLE_DIR:${target}>"
            VERBATIM)
    endif()
endfunction()
