"""Content-only roadmap operations from the helper packaged beside Nexus."""
import json
import subprocess

NAME = "nexus_roadmap"
TOOL = {
    "name": NAME,
    "description": "Generate an example roadmap, render Markdown, or check a page for drift. Supply document contents. Save rendered Markdown with your project file tools.",
    "inputSchema": {"type": "object", "required": ["action"], "additionalProperties": False, "properties": {
        "action": {"enum": ["example", "render", "check"], "type": "string"},
        "data": {"type": "string", "description": "Contents of roadmap.sexp for render or check"},
        "page": {"type": "string", "description": "Existing Markdown, including hand-written prose"},
        "source": {"type": "string", "description": "Relative link from the page to the source data"},
        "evidence": {"type": "object", "additionalProperties": {"type": "string"},
                     "description": "Evidence filenames mapped to contents, applied in filename order"},
    }},
}


def call(helper, arguments):
    body = json.dumps(arguments, ensure_ascii=False, separators=(",", ":")).encode()
    if len(body) > 1024 * 1024:
        return {"isError": True, "content": [{"type": "text", "text": "Roadmap request exceeds 1 MiB"}]}
    proc = subprocess.run([helper, "mcp-call"], input=body, env={}, capture_output=True, timeout=15)
    result = proc.stderr.decode().strip() if proc.returncode else proc.stdout.decode()
    return {"isError": bool(proc.returncode), "content": [{"type": "text", "text": result}]}
