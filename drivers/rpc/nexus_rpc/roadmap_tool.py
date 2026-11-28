"""Content-only roadmap operations from the helper packaged beside Nexus."""
from .tool_helper import call

NAME = "nexus_roadmap"
TOOL = {
    "name": NAME,
    "description": "Generate an example roadmap, render Markdown, or check a page for drift. Supply document contents. Save rendered Markdown with your project file tools.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"enum": ["example", "render", "check", "help", "version"], "type": "string"},
        "topic": {"type": "string", "enum": ["example", "render", "check", "form"]},
        "data": {"type": "string", "description": "Contents of roadmap.sexp for render or check"},
        "page": {"type": "string", "description": "Existing Markdown, including hand-written prose"},
        "source": {"type": "string", "description": "Relative link from the page to the source data"},
        "evidence": {"type": "object", "additionalProperties": {"type": "string"},
                     "description": "Evidence filenames mapped to contents, applied in filename order"},
    }},
}
