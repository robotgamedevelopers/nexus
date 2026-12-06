# Code signing for the one macOS program, Nexus.app (docs/builds.md "One program"): the window and the server are one
# executable, Contents/MacOS/Nexus, signed as one identity, so a macOS privacy grant is made once, to Nexus.app.
#
# Why the identity matters: macOS privacy (TCC) holds a launchd agent's own process responsible for every child it
# starts (and any interactive terminal child spawned inside Nexus.app), so TCC-guarded folder access and protected
# volumes run under the grant of com.robotgamedevelopers.nexus. TCC records grants against the program's designated
# requirement, and knows a bundle by its identifier. With ad-hoc signing every build gets a new cdhash, so existing
# TCC rows mismatch or silently refuse with EPERM across updates.
#
# NEXUS_MAC_SIGN_IDENTITY picks the identity:
#   empty or "auto" (the default)  1. the first valid "Apple Development" identity from the login keychain, if it can
#                                     sign right now (a trial signature at configure);
#                                  2. else a persistent 10-year local self-signed identity ("Nexus Local Signer")
#                                     stored in NEXUS_LOCAL_SIGN_DIR/macos-signing.keychain-db so builds from SSH or
#                                     without an Apple cert still share one designated requirement across builds;
#                                  3. else ad hoc ("-"), said in a warning.
#   "-"                            ad hoc: every build gets a new cdhash
#   anything else                  that identity (a name or SHA-1 from `security find-identity -v -p codesigning`)
# A CI run (CI or GITHUB_ACTIONS set) or NEXUS_TEST_AUTHENTICATOR under "auto" signs ad hoc: test builds are never granted.

set(NEXUS_MAC_SIGN_IDENTITY "auto" CACHE STRING
    "Code-signing identity for Nexus.app: auto (Apple Development or persistent local signer), - (ad hoc), or a name")
set(NEXUS_SIGN_ID "com.robotgamedevelopers.nexus" CACHE STRING
    "Signing identifier of Nexus.app, the window and the server: macOS privacy grants follow it")
set(NEXUS_LOCAL_SIGN_DIR "" CACHE PATH
    "Directory for the persistent local signing keychain (default: $HOME/.nexus/signing, fallback build/.nexus-signing)")
set(NEXUS_MAC_SIGN_KEYCHAIN "" CACHE FILEPATH
    "Optional keychain path passed via --keychain when signing Nexus.app")
option(NEXUS_MAC_SIGN_TRY_APPLE_DEV "Try Apple Development identities before falling back to persistent local signer" ON)

set(NEXUS_MAC_SIGN "-")
set(NEXUS_MAC_SIGN_TEAM "")
set(NEXUS_MAC_SIGN_NAME "ad hoc")
set(NEXUS_SIGN_REQUIREMENT "")

function(_nexus_trial_codesign identity keychain requirement_var out_team out_ok out_err)
    set(trial "${CMAKE_BINARY_DIR}/nexus-sign-trial-${CMAKE_CURRENT_LIST_LINE}")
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

function(_nexus_setup_local_signer out_hash out_keychain out_ok out_err)
    set(sign_dir "")
    if(NOT "${NEXUS_LOCAL_SIGN_DIR}" STREQUAL "")
        execute_process(COMMAND /bin/sh -c
            "mkdir -p \"$1\" && chmod 700 \"$1\" && touch \"$1/.probe\" && rm -f \"$1/.probe\""
            -- "${NEXUS_LOCAL_SIGN_DIR}" RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET TIMEOUT 15)
        if(rc EQUAL 0)
            set(sign_dir "${NEXUS_LOCAL_SIGN_DIR}")
        endif()
    elseif(DEFINED ENV{HOME} AND NOT "$ENV{HOME}" STREQUAL "")
        execute_process(COMMAND /bin/sh -c
            "mkdir -p \"$1\" && chmod 700 \"$1\" && touch \"$1/.probe\" && rm -f \"$1/.probe\""
            -- "$ENV{HOME}/.nexus/signing" RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET TIMEOUT 15)
        if(rc EQUAL 0)
            set(sign_dir "$ENV{HOME}/.nexus/signing")
        endif()
    endif()
    if("${sign_dir}" STREQUAL "")
        set(fallback "${CMAKE_BINARY_DIR}/.nexus-signing")
        execute_process(COMMAND /bin/sh -c
            "mkdir -p \"$1\" && chmod 700 \"$1\" && touch \"$1/.probe\" && rm -f \"$1/.probe\""
            -- "${fallback}" RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET TIMEOUT 15)
        if(rc EQUAL 0)
            set(sign_dir "${fallback}")
        endif()
    endif()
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
lock="$sign_dir/.init.lock"
tmp=""
cleanup() {
    [ -n "$tmp" ] && rm -rf "$tmp" || true
    rmdir "$lock" 2>/dev/null || true
}
trap cleanup EXIT

i=0
while ! mkdir "$lock" 2>/dev/null; do
    i=$((i + 1))
    if [ "$i" -ge 100 ]; then
        echo "timed out waiting for signing keychain lock" >&2
        exit 1
    fi
    sleep 0.05
done

mkdir -p "$sign_dir"
chmod 700 "$sign_dir"

if [ ! -f "$kc" ] || [ ! -f "$pf" ]; then
    pw=$(/usr/bin/openssl rand -hex 24 | tr -d '\r\n')
    printf '%s' "$pw" > "$pf.tmp"
    chmod 600 "$pf.tmp"
    mv -f "$pf.tmp" "$pf"

    tmp=$(mktemp -d "$sign_dir/.tmp.XXXXXX")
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

    rm -f "$kc"
    /usr/bin/security create-keychain -p "$pw" "$kc"
    /usr/bin/security set-keychain-settings "$kc"
    /usr/bin/security unlock-keychain -p "$pw" "$kc"
    /usr/bin/security import "$tmp/signer.p12" -k "$kc" -P "$pw" -T /usr/bin/codesign >/dev/null
    /usr/bin/security set-key-partition-list -S apple-tool:,apple:,codesign: -s -k "$pw" "$kc" >/dev/null
    rm -rf "$tmp"
    tmp=""
else
    chmod 600 "$pf" 2>/dev/null || true
    pw=$(cat "$pf" | tr -d '\r\n')
    /usr/bin/security set-keychain-settings "$kc"
    /usr/bin/security unlock-keychain -p "$pw" "$kc"
fi

cert_hash=$(/usr/bin/security find-certificate -a -Z -c "Nexus Local Signer" "$kc" | \
    sed -n 's/^SHA-1 hash: \([0-9A-Fa-f]*\).*/\1/p' | head -n 1 | tr 'A-F' 'a-f')
if [ -z "$cert_hash" ]; then
    echo "could not locate Nexus Local Signer certificate hash" >&2
    exit 1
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
    _nexus_trial_codesign("${cert_hash}" "${kc_path}" local_req local_team trial_ok trial_err)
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
    if(DEFINED ENV{CI} OR DEFINED ENV{GITHUB_ACTIONS} OR NEXUS_TEST_AUTHENTICATOR)
        message(STATUS "nexus: signing ad hoc (CI/test build; NEXUS_MAC_SIGN_IDENTITY=auto)")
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
            _nexus_trial_codesign("${apple_candidate}" "" empty_req trial_team trial_ok trial_err)
            if(trial_ok AND NOT trial_team STREQUAL "")
                set(NEXUS_MAC_SIGN "${apple_candidate}")
                set(NEXUS_MAC_SIGN_TEAM "${trial_team}")
                set(NEXUS_MAC_SIGN_NAME "${apple_name}")
                set(NEXUS_SIGN_REQUIREMENT "designated => identifier \"${NEXUS_SIGN_ID}\" and anchor apple generic and certificate leaf[subject.OU] = \"${NEXUS_MAC_SIGN_TEAM}\"")
                set(signed_ready TRUE)
                message(STATUS "nexus: signing Nexus.app with \"${NEXUS_MAC_SIGN_NAME}\" (team ${NEXUS_MAC_SIGN_TEAM})")
            else()
                message(STATUS "nexus: \"${apple_name}\" cannot sign here (${trial_err}); trying persistent local signer")
            endif()
        endif()

        if(NOT signed_ready)
            set(local_hash "")
            set(local_kc "")
            set(local_ok FALSE)
            set(local_err "")
            _nexus_setup_local_signer(local_hash local_kc local_ok local_err)
            if(local_ok)
                set(NEXUS_MAC_SIGN "${local_hash}")
                set(NEXUS_MAC_SIGN_KEYCHAIN "${local_kc}")
                set(NEXUS_MAC_SIGN_NAME "Nexus Local Signer")
                set(NEXUS_SIGN_REQUIREMENT "designated => identifier \"${NEXUS_SIGN_ID}\" and certificate root = H\"${local_hash}\"")
                message(STATUS "nexus: signing Nexus.app with persistent local signer (${local_hash}, keychain ${local_kc})")
            else()
                message(WARNING "nexus: persistent local signing unavailable (${local_err}); signing ad hoc, so "
                    "macOS privacy grants to Nexus.app last one build.")
                set(NEXUS_MAC_SIGN "-")
                set(NEXUS_MAC_SIGN_KEYCHAIN "")
                set(NEXUS_MAC_SIGN_TEAM "")
                set(NEXUS_MAC_SIGN_NAME "ad hoc")
                set(NEXUS_SIGN_REQUIREMENT "")
            endif()
        endif()
    endif()
elseif(NEXUS_MAC_SIGN_IDENTITY STREQUAL "-")
    message(STATUS "nexus: signing ad hoc (NEXUS_MAC_SIGN_IDENTITY=-); macOS privacy grants to Nexus.app last one build")
else()
    set(empty_req "")
    set(trial_team "")
    set(trial_ok FALSE)
    set(trial_err "")
    _nexus_trial_codesign("${NEXUS_MAC_SIGN_IDENTITY}" "${NEXUS_MAC_SIGN_KEYCHAIN}" empty_req trial_team trial_ok trial_err)
    if(NOT trial_ok)
        message(FATAL_ERROR "nexus: NEXUS_MAC_SIGN_IDENTITY \"${NEXUS_MAC_SIGN_IDENTITY}\" cannot sign here (${trial_err})")
    endif()
    set(NEXUS_MAC_SIGN "${NEXUS_MAC_SIGN_IDENTITY}")
    set(NEXUS_MAC_SIGN_NAME "${NEXUS_MAC_SIGN_IDENTITY}")
    if(NOT trial_team STREQUAL "")
        set(NEXUS_MAC_SIGN_TEAM "${trial_team}")
        set(NEXUS_SIGN_REQUIREMENT "designated => identifier \"${NEXUS_SIGN_ID}\" and anchor apple generic and certificate leaf[subject.OU] = \"${NEXUS_MAC_SIGN_TEAM}\"")
        message(STATUS "nexus: signing Nexus.app with \"${NEXUS_MAC_SIGN_NAME}\" (team ${NEXUS_MAC_SIGN_TEAM})")
    else()
        set(NEXUS_SIGN_REQUIREMENT "designated => identifier \"${NEXUS_SIGN_ID}\" and certificate root = H\"${NEXUS_MAC_SIGN}\"")
        message(STATUS "nexus: signing Nexus.app with \"${NEXUS_MAC_SIGN_NAME}\"")
    endif()
endif()

function(nexus_sign_program target)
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
            COMMAND /usr/bin/codesign --force --sign "${NEXUS_MAC_SIGN}" ${kc_args} --identifier "${NEXUS_SIGN_ID}"
                --timestamp=none "-r=${NEXUS_SIGN_REQUIREMENT}" "$<TARGET_FILE:${target}>"
            VERBATIM)
    endif()
endfunction()
