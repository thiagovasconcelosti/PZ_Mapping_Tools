"""Carrega o schema dos comandos e valida params (só stdlib)."""
import json
import os
import re

EDITORS = ("tilezed", "buildinged", "worlded")
PORTS = {"tilezed": 47801, "buildinged": 47802, "worlded": 47803}

_HERE = os.path.dirname(os.path.abspath(__file__))
DEFAULT_SCHEMA = os.path.join(os.path.dirname(_HERE), "schema", "pzbridge.schema.json")


class Schema:
    def __init__(self, data):
        self.data = data
        self.protocol = data.get("protocol")
        self.errors = data.get("errors", {})
        self.methods = data["methods"]
        self._by = {}
        for md in self.methods:
            for ed in md.get("editors", EDITORS):
                self._by[(ed, md["name"])] = md

    @classmethod
    def load(cls, path=None):
        path = path or os.environ.get("PZED_SCHEMA") or DEFAULT_SCHEMA
        with open(path, encoding="utf-8") as f:
            return cls(json.load(f))

    @classmethod
    def from_methods(cls, methods_result, base=None):
        """Monta a partir do result de app.methods de um editor vivo."""
        data = {"protocol": base.protocol if base else None,
                "errors": base.errors if base else {}, "methods": methods_result["methods"]}
        return cls(data)

    def get(self, editor, name):
        return self._by.get((editor, name))

    def names(self, editor=None, implemented_only=False):
        if editor:
            return sorted(n for (e, n) in self._by if e == editor
                          and (not implemented_only or self.is_implemented(e, n)))
        return sorted({md["name"] for md in self.methods})

    def is_implemented(self, editor, name):
        """True se o app tem o método (campo 'implemented'; sem o campo = assume que sim)."""
        md = self.get(editor, name)
        if md is None:
            return False
        impl = md.get("implemented")
        return True if impl is None else editor in impl

    def tracks_implementation(self):
        return any("implemented" in md for md in self.methods)

    def suggest(self, name, editor=None, n=3):
        """Nomes parecidos ("quis dizer") por distância de edição."""
        pool = self.names(editor) if editor else self.names()
        tail = name.rsplit(".", 1)[-1].lower()
        limit = max(2, len(name) // 3)
        scored = []
        for c in pool:
            d = edit_distance(name.lower(), c.lower())
            if d > limit:
                if c.rsplit(".", 1)[-1].lower() == tail or name.lower() in c.lower():
                    d = limit
                else:
                    continue
            scored.append((d, c))
        return [c for _, c in sorted(scored)[:n]]

    def editors_for(self, name):
        return [e for e in EDITORS if (e, name) in self._by]

    def default_editor(self, name, params=None, fallback="tilezed"):
        """Editor alvo: único dono do método; batch usa params.editor ou o 1º comando específico."""
        if name == "batch" and params:
            if params.get("editor") in EDITORS:
                return params["editor"]
            for c in params.get("commands", []):
                eds = self.editors_for(c.get("method", ""))
                if len(eds) == 1:
                    return eds[0]
        eds = self.editors_for(name)
        if len(eds) == 1:
            return eds[0]
        env = os.environ.get("PZED_EDITOR")
        return env if env in EDITORS else fallback

    def validate(self, editor, name, params, _path="params"):
        """Lista de erros (vazia = ok). Valida batch recursivamente."""
        md = self.get(editor, name)
        if md is None:
            others = self.editors_for(name)
            if others:
                return [f"{name}: não existe no {editor} (existe em {', '.join(others)})"]
            hint = self.suggest(name)
            return [f"{name}: método desconhecido" + (f" (quis dizer: {', '.join(hint)}?)" if hint else "")]
        errs = []
        check(params if params is not None else {}, md["params"], _path, errs)
        if name == "batch" and not errs:
            for i, c in enumerate(params.get("commands", [])):
                if c.get("method") == "batch":
                    errs.append(f"{_path}.commands[{i}]: batch dentro de batch não é permitido")
                    continue
                errs += self.validate(editor, c["method"], c.get("params", {}),
                                      f"{_path}.commands[{i}]({c['method']})")
        return errs


def edit_distance(a, b):
    prev = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        cur = [i]
        for j, cb in enumerate(b, 1):
            cur.append(min(prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (ca != cb)))
        prev = cur
    return prev[-1]


_TYPES = {
    "object": lambda v: isinstance(v, dict),
    "array": lambda v: isinstance(v, list),
    "string": lambda v: isinstance(v, str),
    "integer": lambda v: isinstance(v, int) and not isinstance(v, bool),
    "number": lambda v: isinstance(v, (int, float)) and not isinstance(v, bool),
    "boolean": lambda v: isinstance(v, bool),
    "null": lambda v: v is None,
}


def check(v, s, path, errs):
    """Subconjunto de JSON Schema usado pelo pzbridge."""
    t = s.get("type")
    if t:
        ts = t if isinstance(t, list) else [t]
        if not any(_TYPES[x](v) for x in ts):
            errs.append(f"{path}: esperado {'/'.join(ts)}, veio {type(v).__name__} ({json.dumps(v)[:40]})")
            return
    if "enum" in s and v not in s["enum"]:
        errs.append(f"{path}: {v!r} fora de {s['enum'][:8]}{'...' if len(s['enum']) > 8 else ''}")
    if isinstance(v, (int, float)) and not isinstance(v, bool):
        if "minimum" in s and v < s["minimum"]:
            errs.append(f"{path}: {v} < mínimo {s['minimum']}")
        if "exclusiveMinimum" in s and v <= s["exclusiveMinimum"]:
            errs.append(f"{path}: {v} deve ser > {s['exclusiveMinimum']}")
        if "maximum" in s and v > s["maximum"]:
            errs.append(f"{path}: {v} > máximo {s['maximum']}")
    if isinstance(v, str) and "pattern" in s and not re.search(s["pattern"], v):
        errs.append(f"{path}: {v!r} não casa com {s['pattern']}")
    if isinstance(v, list):
        if "minItems" in s and len(v) < s["minItems"]:
            errs.append(f"{path}: mínimo {s['minItems']} itens")
        if "maxItems" in s and len(v) > s["maxItems"]:
            errs.append(f"{path}: máximo {s['maxItems']} itens")
        if "items" in s:
            for i, x in enumerate(v):
                check(x, s["items"], f"{path}[{i}]", errs)
    if isinstance(v, dict):
        props = s.get("properties", {})
        for r in s.get("required", []):
            if r not in v:
                errs.append(f"{path}: falta '{r}'")
        ap = s.get("additionalProperties", True)
        for k, x in v.items():
            if k in props:
                check(x, props[k], f"{path}.{k}", errs)
            elif ap is False:
                near = [p for p in props if edit_distance(k.lower(), p.lower()) <= max(1, len(k) // 3)]
                errs.append(f"{path}: campo desconhecido '{k}'"
                            + (f" (quis dizer '{near[0]}'?)" if near else f" (aceitos: {', '.join(props)})"))
            elif isinstance(ap, dict):
                check(x, ap, f"{path}.{k}", errs)
