"""Words for an image a reply names that the window cannot show.

The server refuses a reply image with a code (app/engine/reply_image.h), and sometimes a detail after a
space: "too-large 12582912", "image-too-big 9000x10", "denied /home/x/.ssh". The window keeps the code
on the image's place (ReplyImageSlot.refusal_reason) and says it in these words, as v1.0.80 did
(src/server/reply_image.cpp, src/image_check.cpp).
"""

load("scripts/views/window_words.star", "fill")

# By the server's code. {path} is the reply's own, {detail} what came after the code,
# {width} and {height} a detail that is an extent. A code followed by a space is its
# words when a detail came with it; "" is a code that has no words here. The window's element fills these itself
# (window_reply.star; app/window_prax/elements/reply_look.h), so they are templates and no function.
REFUSALS = {
    "path-not-absolute": "the image's path is not absolute; a reply names an image by its full path, as /dir/file.png",
    "path-too-long": "the image's path is longer than 4096 bytes",
    "path-control-character": "the image's path holds a control character",
    "path-dot-part": "the image's path has a `.`, `..` or empty part; give it plainly",
    "no-project": "the session has no working directory on this server to show images from",
    "missing": "{path} does not exist",
    "unreadable": "{path} cannot be read",
    "outside-project": "{path} is outside the AI's working directory, where reply images come from",
    "denied": "{path} is in a folder which reply images never come from",
    "denied ": "{path} is in {detail}, which reply images never come from",
    "not-regular-file": "{path} is not a regular file",
    "hard-links": "{path} has other hard links, and a reply image must have one name",
    "changed-while-opened": "{path} changed while it was opened; nothing was shown",
    "empty": "{path}: the file is empty",
    "too-large": "{path} is past the 10 MiB an image in a reply may be",
    "too-large ": "{path} is {detail} bytes, past the 10 MiB an image in a reply may be",
    "svg": "{path}: it is SVG, which is not shown (it can carry script); export it as PNG",
    "not-image": "{path}: its bytes are not a PNG, JPEG, GIF or WebP image (whatever its name says)",
    "damaged-header": "{path}: its image header is damaged: no size could be read",
    "damaged-header png": "{path}: its PNG header is damaged: no size could be read",
    "damaged-header jpeg": "{path}: its JPEG header is damaged: no size could be read",
    "damaged-header gif": "{path}: its GIF header is damaged: no size could be read",
    "damaged-header webp": "{path}: its WEBP header is damaged: no size could be read",
    "image-too-big": "{path} is past the 8192 a side and 32 million pixels an image in a reply may be",
    "image-too-big ": "{path} is {width} x {height} pixels, past the 8192 a side and 32 million pixels an image in a reply may be",
    "unknown-session": "this window cannot show that conversation's images",
    "not-found": "{path} is not on the server",
    "unsupported-here": "this server cannot show images from its disk",
    "refused": "{path} was not shown",
    "unreachable": "the server could not be reached for it",
    "unreachable ": "the server could not be reached for it ({detail} tries)",
    "": "{path} was not shown",
}

def reply_image_refusal_text(reason, path):
    """The words for a refused reply image: reason is the server's code (and detail), path the reply's."""
    code, _, detail = reason.partition(" ")
    words = REFUSALS.get(reason)
    if words == None and detail:
        words = REFUSALS.get(code + " ")
    if words == None:
        words = REFUSALS.get(code, REFUSALS[""])
    width, _, height = detail.partition("x")
    return fill(words, path = path, detail = detail, width = width, height = height)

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
    if reply_image_refusal_text("unreachable 3", "/a/b.png") != "the server could not be reached for it (3 tries)":
        fail("an unreachable server's wording counts the tries")
    if reply_image_refusal_text("a-code-not-known", "/a/b.png") != "/a/b.png was not shown":
        fail("an unknown code still says something")
    for code in REFUSALS:
        if reply_image_refusal_text(code, "/p.png") == "":
            fail("no words for " + code)
