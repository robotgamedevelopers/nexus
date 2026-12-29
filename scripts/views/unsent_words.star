"""Words for the file of unsent text (app/engine/composer_checkpoint.h): what the window says in the conversation when it
could not be read at the start, or cannot be written. Prompts go to the server all the same."""

_WHY = {
    "too-large": "the images in your unsent messages are together more than 64 MiB",
    "not-written": "its file cannot be written",
}

def unsent_set_aside_text(path):
    """The file was damaged, too large or of another version; `path` is where it is now."""
    return "The text you had not sent could not be read, so the window starts without it. The file is kept as " + path + "."

def unsent_commands_text(path):
    """What was typed is there; the messages that had no answer when the window ended are not."""
    return "Messages that were on their way when the window last closed could not be read: check the conversation for them. The file is kept as " + path + "."

def unsent_unreadable_text(path):
    """The file could not be read, and not moved either: it is left as it is, and nothing is written over it."""
    return "The text you had not sent could not be read, and nothing you type is kept past this run. The file is " + path + "."

def unsent_not_kept_text(path, why):
    """The file cannot be written; it is tried again until it can. `why` is the writer's code."""
    why = _WHY.get(why, _WHY["not-written"])
    return "What you type is not being saved (" + why + "), so it would be lost if the window closed. Prompts are sent as always. The file is " + path + "."

def test_the_words_name_the_file():
    for text in [unsent_set_aside_text("/w/x.bin"), unsent_commands_text("/w/x.bin"), unsent_unreadable_text("/w/x.bin"),
                 unsent_not_kept_text("/w/x.bin", "too-large"), unsent_not_kept_text("/w/x.bin", "")]:
        if "/w/x.bin" not in text:
            fail("the file is named: " + text)
    if "64 MiB" not in unsent_not_kept_text("/w/x.bin", "too-large"):
        fail("and why it cannot be written")
