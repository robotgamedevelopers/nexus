"""Words for the file of unsent text (app/engine/composer_checkpoint.h): what the window says in the conversation when it
could not be read at the start, or cannot be written. Prompts go to the server all the same."""

def unsent_set_aside_text(path):
    """The file was damaged, too large or of another version; `path` is where it is now."""
    return "The text you had not sent could not be read, so the window starts without it. The file is kept as " + path + "."

def unsent_unreadable_text(path):
    """The file could not be read, and not moved either: it is left as it is, and nothing is written over it."""
    return "The text you had not sent could not be read, and nothing you type is kept past this run. The file is " + path + "."

def unsent_not_kept_text(path, why):
    """The file cannot be written; it is tried again until it can."""
    return "What you type is not being saved (" + why + "), so it would be lost if the window closed. Prompts are sent as always. The file is " + path + "."

def test_the_words_name_the_file():
    for text in [unsent_set_aside_text("/w/x.bin"), unsent_unreadable_text("/w/x.bin"), unsent_not_kept_text("/w/x.bin", "disk full")]:
        if "/w/x.bin" not in text:
            fail("the file is named: " + text)
    if "(disk full)" not in unsent_not_kept_text("/w/x.bin", "disk full"):
        fail("and why it cannot be written")
