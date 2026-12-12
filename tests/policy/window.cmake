file(REMOVE_RECURSE "${ROOT}")
file(MAKE_DIRECTORY "${ROOT}/rules" "${ROOT}/activated" "${ROOT}/notices")
file(COPY "${RULES}/client" DESTINATION "${ROOT}/rules")
file(READ "${CMAKE_CURRENT_LIST_DIR}/fixtures/plugins/config.json" config)
string(JSON config SET "${config}" account_auto_label [["rotate"]])
string(JSON config SET "${config}" overlay_opacity 0.35)
string(JSON config SET "${config}" quote_style [[{"show_marks":true,"outline_width":1}]])
string(JSON config SET "${config}" message_card [[{"fill":"#edf2ea","ink":"#192218","email_ink":"#557799","text_size":38,"radius":24}]])
string(JSON config SET "${config}" transcript_style [[{"fill":"#102030","ink":"#f0e0d0","person_ink":"#9a9a9a","notice_ink":"#ffa0a0","status_ink":"#cfdfa0","radius":12,"show_notices":false,"show_tools":false}]])
string(JSON config SET "${config}" account_shortcuts [[{"Command+ArrowUp":"custom"}]])
file(WRITE "${ROOT}/rules/config.json" "${config}")
file(WRITE "${ROOT}/rules/client.star" [=[
load("client/window.star", stock = "handle")
def handle(event, state, config):
    if event in ["quote_marks", "quote_width"]: return stock(event, state, config)
    if event == "prompt_key":
        return [{"op": "queue", "text": "edited " + state["text"]}]
    window = stock(event, state, config)
    if state["group"] == "verify-sign-in":
        account = state.get("sign_in_account")
        if account and account["email"] == 'selected@example.test' and account["label"] == 'Work "team"':
            window["overlay_opacity"] = 0.25
    if state["group"] == "validate-style":
        cases = [
            None, {}, {"ink": "#aAbBcC", "radius": 0}, {"radius": 64},
            "bad", {"fill": False}, {"notice_ink": "#234"}, {"status_ink": "#zzzzzz"},
            {"radius": 65}, {"radius": -1}, {"radius": True}, {"show_notices": 0},
            {"show_tools": "false"}, {"show_tool": False},
        ]
        style = cases[state["active_tab"]]
        if style == None:
            window.pop("transcript_style")
        else:
            window["transcript_style"] = style
        window["overlay_opacity"] = 0.125
    window["shortcuts"].append(["Command+K", "zoom", 2])
    return window
]=])
execute_process(COMMAND "${TOOL}" apply client "${ROOT}/rules" "${ROOT}/activated" COMMAND_ERROR_IS_FATAL ANY)
string(JSON config SET "${config}" transcript_style show_notices true)
string(JSON config SET "${config}" transcript_style show_tools true)
string(JSON config SET "${config}" transcript_style command_ink [["#dc7334"]])
string(JSON config SET "${config}" transcript_style panel_fill [["#182134"]])
string(JSON config SET "${config}" transcript_style tool_prompts [[{"Bash":"$ "}]])
file(WRITE "${ROOT}/rules/config.json" "${config}")
execute_process(COMMAND "${TOOL}" apply client "${ROOT}/rules" "${ROOT}/notices" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CHECK}" "${ROOT}/live.json" "${ROOT}/activated/policy.bundle.json"
    "${ROOT}/notices/policy.bundle.json" COMMAND_ERROR_IS_FATAL ANY)

file(MAKE_DIRECTORY "${ROOT}/centered")
file(COPY_FILE "${RULES}/client.star" "${ROOT}/rules/client.star")
file(WRITE "${ROOT}/rules/config.json" [[{"centered_account_menu":true,"sign_in_on_select":true,"hold_on_enter":true,"prompt_style":{"width":98},"transcript_style":{"glyph_peak":3,"glyph_seconds":0.4,"glyph_stagger":0.055,"person_bold":true,"person_flash_peak":3,"person_flash_seconds":0.45},"nova_ais":{"providers":{"codex":"ChatGPT"}},"message_card":{"side_extension":20},"account_picker_shortcuts":{"ArrowDown":"next","Command+ArrowDown":"next"}}]])
execute_process(COMMAND "${TOOL}" apply client "${ROOT}/rules" "${ROOT}/centered" COMMAND_ERROR_IS_FATAL ANY)
file(MAKE_DIRECTORY "${ROOT}/alternative")
file(WRITE "${ROOT}/rules/client.star" [=[
load("client/window.star", base = "handle")
def handle(event, state, config):
    if event == "overlay":
        return {"code":"KeyJ","modifiers":"Command+Shift"}
    window = base(event, state, config)
    if event == "window" and state["tab"] == "ai":
        window["tab_style"] = {"fill":"#112233","selected_fill":"#f08050","selected_opacity":0.75,"selected_weight":500,"gap":6}
        window["prompt_style"] = {"fill":"#221144","width":72,"caret_height":18,"caret_aspect":0.75,"caret_seconds":2,"caret_curve":[[0,0],[0.2,0],[0.7,1],[1,0]]}
        window["transcript_style"] = {"scanner_gap":8,"scanner_curve":[[0,1],[0.3,1],[1,0]]}
        window["message_card"] = {"fill":"#223344","selector_width_em":19,"selected_radius":3}
        window["tab_titles"] = ["Home", "Session"]
        window["panels"] = ["account"]
        window["account_items"] = [{"text":"Use my work account", "action":"select:b"}]
        window["shortcuts"] = [["Command+K","account_action","select:b"]]
    return window
]=])
execute_process(COMMAND "${TOOL}" apply client "${ROOT}/rules" "${ROOT}/alternative" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CHECK}" --centered-accounts "${ROOT}/centered/policy.bundle.json"
    "${ROOT}/alternative/policy.bundle.json" COMMAND_ERROR_IS_FATAL ANY)

file(WRITE "${ROOT}/rules/config.json" "${config}")

# Exercise the fixture's server application with its own config under the test root.
file(COPY "${RULES}/server" DESTINATION "${ROOT}/rules")
file(COPY_FILE "${CMAKE_CURRENT_LIST_DIR}/fixtures/plugins/server.star" "${ROOT}/rules/server.star")
file(WRITE "${ROOT}/message.json" [=[{"ai":"word-count","text":"one two three","intent":"send"}]=])
execute_process(COMMAND "${TOOL}" preview server "${ROOT}/rules" app.message INPUT_FILE "${ROOT}/message.json"
    OUTPUT_VARIABLE reply OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
string(JSON words GET "${reply}" 0 text)
if(NOT words STREQUAL "3 words")
    message(FATAL_ERROR "word-count fixture returned ${reply}")
endif()

# The same server executable resolves a fork-defined command and changes wrap behavior from JSON.
file(COPY_FILE "${RULES}/server.star" "${ROOT}/rules/server.star")
string(JSON config SET "${config}" account_navigation [[{"steps":{"custom":-1},"wrap":false}]])
file(WRITE "${ROOT}/rules/config.json" "${config}")
file(WRITE "${ROOT}/choice.json" [[{"current":"a","linked":["a","b"],"command":"custom"}]])
execute_process(COMMAND "${TOOL}" preview server "${ROOT}/rules" account_command INPUT_FILE "${ROOT}/choice.json"
    OUTPUT_VARIABLE choice OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT choice STREQUAL "\"a\"")
    message(FATAL_ERROR "bounded account command returned ${choice}")
endif()
string(JSON config SET "${config}" account_navigation wrap true)
file(WRITE "${ROOT}/rules/config.json" "${config}")
execute_process(COMMAND "${TOOL}" preview server "${ROOT}/rules" account_command INPUT_FILE "${ROOT}/choice.json"
    OUTPUT_VARIABLE choice OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT choice STREQUAL "\"b\"")
    message(FATAL_ERROR "wrapped account command returned ${choice}")
endif()

file(WRITE "${ROOT}/new-session.json" [[{"ai":"ai","source":null,"defaults":{"account":"","instance":"","model":"","effort":""},"roster":{"linked":["a","b"],"preferred":"b","instances":[]}}]])
foreach(mode preferred first)
    if(mode STREQUAL "first")
        string(JSON config SET "${config}" account_default [["first"]])
        file(WRITE "${ROOT}/rules/config.json" "${config}")
    endif()
    execute_process(COMMAND "${TOOL}" preview server "${ROOT}/rules" app.new_session INPUT_FILE "${ROOT}/new-session.json"
        OUTPUT_VARIABLE reply OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
    string(JSON chosen GET "${reply}" account)
    if((mode STREQUAL "preferred" AND NOT chosen STREQUAL "b") OR (mode STREQUAL "first" AND NOT chosen STREQUAL "a"))
        message(FATAL_ERROR "expected ${mode} default, got ${chosen}")
    endif()
endforeach()

# Null-valued sections and trailing-slash home must not crash or double-slash housekeeping/process_wall.
file(COPY "${RULES}/server" DESTINATION "${ROOT}/rules")
file(COPY_FILE "${RULES}/server.star" "${ROOT}/rules/server.star")
string(JSON null_cfg SET "${config}" housekeeping null)
string(JSON null_cfg SET "${null_cfg}" process_wall null)
file(WRITE "${ROOT}/rules/config.json" "${null_cfg}")
file(WRITE "${ROOT}/hk.json" [[{"home":"/Users/glenn/","ai_dirs":[],"temp":[]}]])
execute_process(COMMAND "${TOOL}" preview server "${ROOT}/rules" housekeeping INPUT_FILE "${ROOT}/hk.json"
    OUTPUT_VARIABLE hk_out OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
string(JSON hk_jobs GET "${hk_out}" jobs)
string(JSON hk_root GET "${hk_out}" roots 0)
if(NOT hk_jobs STREQUAL "/Users/glenn/.nexus-jobs" OR NOT hk_root STREQUAL "/Users/glenn/NexusWorkspaces")
    message(FATAL_ERROR "housekeeping trailing-slash/null check failed: ${hk_out}")
endif()
file(WRITE "${ROOT}/wall.json" [[{"home":"/Users/glenn/","ai_dirs":[],"temp":[],"install":[],"harness_state":[]}]])
execute_process(COMMAND "${TOOL}" preview server "${ROOT}/rules" process_wall INPUT_FILE "${ROOT}/wall.json"
    OUTPUT_VARIABLE wall_out OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
string(JSON wall_write GET "${wall_out}" write 0)
if(NOT wall_write STREQUAL "/Users/glenn/NexusWorkspaces")
    message(FATAL_ERROR "process_wall trailing-slash/null check failed: ${wall_out}")
endif()

# client/accounts.star: missing highlighted with non-empty accounts must resolve to the default option instead of emitting empty "sign_in:"/"select:".
file(COPY "${RULES}/client" DESTINATION "${ROOT}/rules")
file(COPY_FILE "${RULES}/client.star" "${ROOT}/rules/client.star")
file(WRITE "${ROOT}/rules/config.json" "${config}")
file(WRITE "${ROOT}/acct.json" [[{"tab":"ai","type":"ai","prompt_open":true,"has_status":false,"active_tab":0,"account_picker_open":true,"needs_sign_in":false,"tab_count":1,"group":"","ui":{"accounts":[{"name":"work","label":"w"}]}}]])
execute_process(COMMAND "${TOOL}" preview client "${ROOT}/rules" app.window INPUT_FILE "${ROOT}/acct.json"
    OUTPUT_VARIABLE acct_out OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(acct_out MATCHES "\"select:\"" OR acct_out MATCHES "\"sign_in:\"" OR NOT acct_out MATCHES "\"sign_in:work\"")
    message(FATAL_ERROR "client/accounts.star confirm fell back to empty action: ${acct_out}")
endif()
