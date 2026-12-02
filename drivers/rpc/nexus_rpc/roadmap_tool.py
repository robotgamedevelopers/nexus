"""Roadmap operations from the helper packaged beside Nexus: document contents, or paths in the AI's project."""
from .tool_helper import call as call_helper

NAME = "nexus_roadmap"
TOOL = {
    "name": NAME,
    "description": "Generate an example roadmap, render Markdown, or check a page for drift. Give each document as "
                   "contents (data, page) or by its path in your project (dataPath, pagePath, relative to it): render "
                   "with pagePath writes the page there; otherwise save rendered Markdown with your project file tools.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"enum": ["example", "render", "check", "help", "version"], "type": "string"},
        "topic": {"type": "string", "enum": ["example", "render", "check", "form"]},
        "data": {"type": "string", "description": "Contents of roadmap.sexp for render or check"},
        "page": {"type": "string", "description": "Existing Markdown, including hand-written prose"},
        "dataPath": {"type": "string", "description": "The roadmap data's path in your project, e.g. docs/roadmap.sexp, in place of data"},
        "pagePath": {"type": "string", "description": "The page's path in your project, e.g. ROADMAP.md, in place of page; render writes it"},
        "source": {"type": "string", "description": "Relative link from the page to the source data"},
        "evidence": {"type": "object", "additionalProperties": {"type": "string"},
                     "description": "Evidence filenames mapped to contents, applied in filename order"},
    }},
}


def call(helper, arguments, project=None):
    """`project`: the AI's project directory, the root its paths are read and written under (tools/roadmap paths.go)."""
    return call_helper(helper, arguments, *([project] if project else []))
