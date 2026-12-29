"""What a model is called where its name alone would not tell two rows apart (v1.0.80 drivers/claude/src/catalog.ts
contextLabels): one model offered with two contexts is "fable (1M)" and "fable (standard)"."""

def catalog_labels(catalog):
    """`catalog` is a model_catalog fact (app/sync/picker_info.h). {name: label}, for the names that need one alone."""
    return {
        name: of["family"] + " (" + (of["context"].upper() or "standard") + ")"
        for name, of in catalog.get("contexts", {}).items()
    }

def test_catalog_labels():
    got = catalog_labels({"contexts": {
        "fable": {"family": "fable", "context": "1m"},
        "claude-fable-5-2": {"family": "fable", "context": ""},
    }})
    if got != {"fable": "fable (1M)", "claude-fable-5-2": "fable (standard)"} or catalog_labels({}) != {}:
        fail(got)
