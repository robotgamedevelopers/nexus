"""Words for an image a reply names that the window cannot show.

The server refuses a reply image with a code (app/engine/reply_image.h), and sometimes a detail after a
space: "too-large 12582912", "image-too-big 9000x10", "denied /home/x/.ssh". The window keeps the code
on the image's place (ReplyImageSlot.refusal_reason) and says it in these words, as v1.0.80 did
(src/server/reply_image.cpp, src/image_check.cpp).
"""

def _bytes_words(detail):
    if not detail.isdigit():
        return "too many bytes"
    return detail + " bytes"

_WORDS = {
    "path-not-absolute": lambda path, detail: "the image's path is not absolute; a reply names an image by its full path, as /dir/file.png",
    "path-too-long": lambda path, detail: "the image's path is longer than 4096 bytes",
    "path-control-character": lambda path, detail: "the image's path holds a control character",
    "path-dot-part": lambda path, detail: "the image's path has a `.`, `..` or empty part; give it plainly",
    "no-project": lambda path, detail: "the session has no working directory on this server to show images from",
    "missing": lambda path, detail: path + " does not exist",
    "unreadable": lambda path, detail: path + " cannot be read",
    "outside-project": lambda path, detail: path + " is outside the AI's working directory, where reply images come from",
    "denied": lambda path, detail: path + " is in " + (detail or "a folder") + ", which reply images never come from",
    "not-regular-file": lambda path, detail: path + " is not a regular file",
    "hard-links": lambda path, detail: path + " has other hard links, and a reply image must have one name",
    "changed-while-opened": lambda path, detail: path + " changed while it was opened; nothing was shown",
    "empty": lambda path, detail: path + ": the file is empty",
    "too-large": lambda path, detail: path + " is " + _bytes_words(detail) + ", past the 10 MiB an image in a reply may be",
    "svg": lambda path, detail: path + ": it is SVG, which is not shown (it can carry script); export it as PNG",
    "not-image": lambda path, detail: path + ": its bytes are not a PNG, JPEG, GIF or WebP image (whatever its name says)",
    "damaged-header": lambda path, detail: path + ": its " + (detail.upper() or "image") + " header is damaged: no size could be read",
    "image-too-big": lambda path, detail: path + " is " + (detail.replace("x", " x ") or "too many") + " pixels, past the 8192 a side and 32 million pixels an image in a reply may be",
    "unknown-session": lambda path, detail: "this window cannot show that conversation's images",
    "not-found": lambda path, detail: path + " is not on the server",
    "unsupported-here": lambda path, detail: "this server cannot show images from its disk",
    "refused": lambda path, detail: path + " was not shown",
    "unreachable": lambda path, detail: path + " could not be fetched: the server did not answer",
}

def reply_image_refusal_text(reason, path):
    """The words for a refused reply image: reason is the server's code (and detail), path the reply's."""
    code = reason
    detail = ""
    space = reason.find(" ")
    if space >= 0:
        code = reason[:space]
        detail = reason[space + 1:]
    words = _WORDS.get(code)
    if words == None:
        return path + " was not shown"
    return words(path, detail)

def test_reply_image_refusal_text():
    if reply_image_refusal_text("outside-project", "/a/b.png") != "/a/b.png is outside the AI's working directory, where reply images come from":
        fail("outside-project wording")
    if reply_image_refusal_text("too-large 12582912", "/a/b.png") != "/a/b.png is 12582912 bytes, past the 10 MiB an image in a reply may be":
        fail("too-large wording carries the size")
    if reply_image_refusal_text("image-too-big 9000x10", "/a/b.png") != "/a/b.png is 9000 x 10 pixels, past the 8192 a side and 32 million pixels an image in a reply may be":
        fail("image-too-big wording carries the extent")
    if reply_image_refusal_text("denied /h/.ssh", "/h/.ssh/k.png") != "/h/.ssh/k.png is in /h/.ssh, which reply images never come from":
        fail("denied wording names the folder")
    if reply_image_refusal_text("damaged-header png", "/a/b.png") != "/a/b.png: its PNG header is damaged: no size could be read":
        fail("damaged-header wording names the kind")
    if reply_image_refusal_text("a-code-not-known", "/a/b.png") != "/a/b.png was not shown":
        fail("an unknown code still says something")
    for code in _WORDS:
        if reply_image_refusal_text(code, "/p.png") == "":
            fail("no words for " + code)
