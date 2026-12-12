"""The shipped browser handoff and catalog choices. Never read an account or a profile."""

import json
import re
from dataclasses import dataclass
from pathlib import Path
from types import MappingProxyType

from .account_runtime import PROVIDERS as RPC_PROVIDERS


@dataclass(frozen=True)
class SignIn:
    label: str
    flow: str
    catalog: str
    after_login: bool
    host: str = ""
    path: str = ""
    device_path: str = ""


def _read(rows):
    # This table selects existing handlers. It cannot add a login module or a command.
    if rows.keys() != RPC_PROVIDERS | {"claude"}:
        raise ValueError("signin.json must describe every RPC provider and Claude")
    result = {}
    for name, fields in rows.items():
        row = SignIn(**fields)
        if not re.fullmatch(r"[A-Za-z0-9 -]+", row.label) or type(row.after_login) is not bool:
            raise ValueError(f"Invalid sign-in metadata for {name}")
        if row.catalog not in ("app-server", "stream-json", "serve", "signed-acp"):
            raise ValueError(f"Unknown catalog protocol for {name}")
        if name in RPC_PROVIDERS:
            if row.flow not in ("browser", "device", "paste") or not re.fullmatch(r"[a-z0-9.-]+", row.host):
                raise ValueError(f"Invalid RPC browser handoff for {name}")
            if row.flow == "browser":
                if not row.path.startswith("/") or not row.device_path.startswith("/"):
                    raise ValueError(f"Missing browser or device path for {name}")
            elif row.path or row.device_path:
                raise ValueError(f"Unexpected browser paths for {name}")
        elif row.flow != "external" or row.after_login or row.host or row.path or row.device_path:
            raise ValueError(f"Unexpected RPC handoff for {name}")
        result[name] = row
    return MappingProxyType(result)


SIGN_IN = _read(json.loads(Path(__file__).with_name("signin.json").read_text(encoding="utf-8")))
