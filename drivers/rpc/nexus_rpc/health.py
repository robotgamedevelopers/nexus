"""nexus_health's answer (roadmap fa-health; Aurora, 2026-12-01: one short call before long work): are the AI's tools
up, does the bus deliver, and its sub-agent slots. The words are defined once, in tests/driver/health_cases.json, and
said the same by the Claude driver (drivers/claude/src/health.ts healthText). Nothing here does I/O: the caller asks
the bus and reads the slots (driver.Turn.health)."""


def bus_line(bus):
    """The bus's line. bus is {"kind": "query", "error": ..., "text": ...} with the server's answer to a pending query;
    {"kind": "native"} for an AI that sends natively on a server that answers no bus query; {"kind": "sender"} for one
    that sends over the message bus; {"kind": "none"} for one with no bus."""
    kind = bus["kind"]
    if kind == "query":
        said = bus["text"].split("\n", 1)[0]
        if bus["error"]:
            return f"Bus: not answering: {said.rstrip('.')}."
        # "Waiting 3 (2 in driver, oldest 18m)": the count, then what the server says of where they are.
        count, _, where = said.removeprefix("Waiting ").partition(" (")
        where = f" ({where}" if where else ""
        return f"Bus: delivering; {count} message{'' if count == '1' else 's'} waiting for this turn{where}."
    if kind == "native":
        return ("Bus: nexus_bus_send is yours; delivery is not checked here (this nexus server answers no bus query:"
                " update it).")
    if kind == "sender":
        return "Bus: you send over the message bus (nexus_bus_send); delivery is not checked here."
    return "Bus: none for this AI."


def health_text(drops, bus, capacity):
    """The whole answer: drops are the (cause, outcome) of each time the tools dropped and came back on this host,
    oldest first; capacity is the slots' readout (spawn_slots)."""
    tools = "Tools: up (this call came over them)."
    if drops:
        tools += (f" They dropped and came back {len(drops)} time{'s' if len(drops) != 1 else ''} on this host; the"
                  f" last cause: {drops[-1][0]}.")
    return "\n".join([tools, bus_line(bus), capacity])
