"""Templates de lote com variáveis: {{w}}, {{x + w - 1}}, {{max(w, h) * 2}}.

  pzed run sala.json w=6 h=4 x=10 y=10

Uma string que é só "{{expr}}" vira o valor (número continua número); dentro de um texto maior
("room_{{n}}") vira texto. Padrões no próprio arquivo: {"vars": {"w": 4}, "commands": [...]}.
Expressões: números, variáveis, + - * / // % **, parênteses, comparações, `a if c else b`
e as funções min, max, abs, round, int, float, str.
"""
import ast
import operator
import re

_EXPR = re.compile(r"\{\{\s*(.+?)\s*\}\}")
_BIN = {ast.Add: operator.add, ast.Sub: operator.sub, ast.Mult: operator.mul, ast.Div: operator.truediv,
        ast.FloorDiv: operator.floordiv, ast.Mod: operator.mod, ast.Pow: operator.pow}
_CMP = {ast.Eq: operator.eq, ast.NotEq: operator.ne, ast.Lt: operator.lt, ast.LtE: operator.le,
        ast.Gt: operator.gt, ast.GtE: operator.ge}
_FUNCS = {"min": min, "max": max, "abs": abs, "round": round, "int": int, "float": float, "str": str}


class TemplateError(ValueError):
    pass


def evaluate(expr, variables):
    try:
        tree = ast.parse(expr, mode="eval")
    except SyntaxError as e:
        raise TemplateError(f"expressão inválida '{expr}': {e.msg}") from None

    def ev(n):
        if isinstance(n, ast.Expression):
            return ev(n.body)
        if isinstance(n, ast.Constant) and isinstance(n.value, (int, float, str, bool)):
            return n.value
        if isinstance(n, ast.Name):
            if n.id in variables:
                return variables[n.id]
            if n.id in ("true", "True"):
                return True
            if n.id in ("false", "False"):
                return False
            raise TemplateError(f"variável '{n.id}' não definida (passe {n.id}=valor)")
        if isinstance(n, ast.BinOp) and type(n.op) in _BIN:
            a, b = ev(n.left), ev(n.right)
            r = _BIN[type(n.op)](a, b)
            if isinstance(r, float) and r.is_integer() and type(n.op) is ast.Div:
                r = int(r)
            return r
        if isinstance(n, ast.UnaryOp) and isinstance(n.op, (ast.USub, ast.UAdd, ast.Not)):
            v = ev(n.operand)
            return -v if isinstance(n.op, ast.USub) else (+v if isinstance(n.op, ast.UAdd) else not v)
        if isinstance(n, ast.Compare) and all(type(o) in _CMP for o in n.ops):
            left = ev(n.left)
            for op, c in zip(n.ops, n.comparators):
                right = ev(c)
                if not _CMP[type(op)](left, right):
                    return False
                left = right
            return True
        if isinstance(n, ast.BoolOp):
            vals = [ev(v) for v in n.values]
            return all(vals) if isinstance(n.op, ast.And) else any(vals)
        if isinstance(n, ast.IfExp):
            return ev(n.body) if ev(n.test) else ev(n.orelse)
        if isinstance(n, ast.Call) and isinstance(n.func, ast.Name) and n.func.id in _FUNCS and not n.keywords:
            return _FUNCS[n.func.id](*[ev(a) for a in n.args])
        raise TemplateError(f"expressão não permitida em '{expr}'")

    return ev(tree)


def render(value, variables):
    """Substitui {{...}} recursivamente em dicts/listas/strings."""
    if isinstance(value, str):
        m = _EXPR.fullmatch(value.strip())
        if m:
            return evaluate(m.group(1), variables)
        return _EXPR.sub(lambda mm: str(evaluate(mm.group(1), variables)), value)
    if isinstance(value, list):
        return [render(v, variables) for v in value]
    if isinstance(value, dict):
        return {render(k, variables) if isinstance(k, str) else k: render(v, variables) for k, v in value.items()}
    return value


def names_used(value, out=None):
    out = set() if out is None else out
    if isinstance(value, str):
        for m in _EXPR.finditer(value):
            try:
                tree = ast.parse(m.group(1), mode="eval")
            except SyntaxError:
                continue
            out |= {n.id for n in ast.walk(tree) if isinstance(n, ast.Name)} - set(_FUNCS) - {"true", "false", "True", "False"}
    elif isinstance(value, list):
        for v in value:
            names_used(v, out)
    elif isinstance(value, dict):
        for k, v in value.items():
            names_used(k, out)
            names_used(v, out)
    return out


def apply(data, variables):
    """data = conteúdo do arquivo. Tira "vars" (padrões), junta com as variáveis passadas e renderiza."""
    defaults = {}
    if isinstance(data, dict) and isinstance(data.get("vars"), dict):
        data = dict(data)
        defaults = data.pop("vars")
    merged = dict(defaults)
    merged.update(variables or {})
    missing = sorted(names_used(data) - set(merged))
    if missing:
        raise TemplateError("faltam variáveis: " + ", ".join(f"{m}=..." for m in missing))
    return render(data, merged)
