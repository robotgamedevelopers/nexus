"""Packaged launcher rules. Only these modules, never a profile, receive these pure codecs."""
from functools import cache
from pathlib import Path

import starlark

_MODULES = ("ai_identity", "nova_steer", "git_policy", "nexus_policy")


def _python(value):
    # from_value turns tuples into lists. Preserve the launcher's public route and roster types.
    if isinstance(value, tuple):
        return tuple(_python(x) for x in value)
    if isinstance(value, starlark.StarlarkList):
        return [_python(x) for x in value]
    if isinstance(value, starlark.Dict):
        return {k: _python(v) for k, v in value.items()}
    return starlark.from_value(value)


_CODECS = {"py_repr": starlark.BuiltinFunction("py_repr", lambda x: repr(_python(x))), "print": None}


@cache
def _module(name):
    if name not in _MODULES:
        raise ValueError("unknown launcher policy module")
    path = Path(__file__).with_name(name + ".star")
    module = starlark.exec_file(path.read_text(encoding="utf-8"), filename=path.name, universal=_CODECS)
    module.freeze()
    return module


def call(module, function, *args):
    """Pass immutable data, never source, environment, descriptors or Python host objects."""
    try:
        rules = _module(module)
        if not rules.has(function):
            raise ValueError("unknown launcher policy function")
        # Each evaluation has a fresh scope. Include the frozen globals for calls between rules.
        result = starlark.eval("_rule(*_args)", _rule=rules.get(function), _args=starlark.to_value(args),
                               **_CODECS, **rules.globals)
        return _python(result)
    except starlark.EvalError as exc:
        raise ValueError(exc.message) from None
