"""Standard TOML parsing for developer input/configuration tools."""
from __future__ import annotations

try:
    import tomllib
except ModuleNotFoundError:
    import tomli as tomllib


def parse_sections(text: str) -> dict:
    data = tomllib.loads(text.lstrip('\ufeff'))
    sections = dict(data)
    # Older callers address nested tables as e.g. "program.image". Retain
    # those aliases while correctly handling quoted keys, arrays and strings.
    def aliases(prefix, table):
        for key, value in table.items():
            if isinstance(value, dict):
                name = prefix + '.' + key if prefix else key
                sections.setdefault(name, value)
                aliases(name, value)
    aliases('', data)
    sections.setdefault('', {key: value for key, value in data.items()
                             if not isinstance(value, dict)})
    return sections
