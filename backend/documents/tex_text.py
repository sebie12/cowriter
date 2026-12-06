"""Plain text for the TeX math in extracted documents, for search only.

OCR'd tables and formulas keep their TeX (``\\(0.45 \\pm 0.01\\)``, ``\\(e_{b}\\)``) so they can be
shown as math, but searches and evidence quotes spell the same thing "0.45 ± 0.01" and "eb".
``flatten_math`` rewrites only the math spans (``\\( \\)``, ``\\[ \\]``, ``$ $``, ``$$ $$``):
symbols become Unicode, font and text commands keep their argument, and sub/superscripts are
joined to their base, the way PDF text layers write them.
"""

import re

_SYMBOLS = {
    "pm": "±", "mp": "∓", "times": "×", "cdot": "·", "div": "÷", "leq": "≤", "le": "≤",
    "geq": "≥", "ge": "≥", "neq": "≠", "ne": "≠", "approx": "≈", "sim": "~", "simeq": "≃",
    "equiv": "≡", "propto": "∝", "infty": "∞", "partial": "∂", "nabla": "∇", "sum": "∑",
    "prod": "∏", "int": "∫", "sqrt": "√", "star": "⋆", "odot": "⊙", "oplus": "⊕",
    "rightarrow": "→", "to": "→", "leftarrow": "←", "Rightarrow": "⇒", "in": "∈", "deg": "°",
    "circ": "°", "prime": "′", "ldots": "...", "dots": "...", "cdots": "...", "%": "%",
    "alpha": "α", "beta": "β", "gamma": "γ", "delta": "δ", "epsilon": "ε", "varepsilon": "ε",
    "zeta": "ζ", "eta": "η", "theta": "θ", "vartheta": "θ", "iota": "ι", "kappa": "κ",
    "lambda": "λ", "mu": "μ", "nu": "ν", "xi": "ξ", "pi": "π", "varpi": "ϖ", "rho": "ρ",
    "sigma": "σ", "tau": "τ", "upsilon": "υ", "phi": "φ", "varphi": "φ", "chi": "χ",
    "psi": "ψ", "omega": "ω", "Gamma": "Γ", "Delta": "Δ", "Theta": "Θ", "Lambda": "Λ",
    "Xi": "Ξ", "Pi": "Π", "Sigma": "Σ", "Phi": "Φ", "Psi": "Ψ", "Omega": "Ω",
}
# Commands that only change spacing or sizing; dropped.
_SILENT = {
    "left", "right", "big", "Big", "bigg", "Bigg", "quad", "qquad", "displaystyle",
    "textstyle", "limits", "nolimits", ",", ";", ":", "!", " ",
}

_MATH = re.compile(r"\\\((.+?)\\\)|\\\[(.+?)\\\]|\$\$(.+?)\$\$|(?<![\\\w$])\$(?=\S)([^$\n]+?)(?<=\S)\$(?!\d)", re.DOTALL)
_COMMAND = re.compile(r"\\([A-Za-z]+|[,;:! %])")
_SCRIPT = re.compile(r"\s*[_^]\s*")


def flatten_tex(math: str) -> str:
    """Plain text for one math expression."""

    def command(match: re.Match) -> str:
        name = match.group(1)
        if name in _SILENT:
            return " "
        if name in _SYMBOLS:
            return f" {_SYMBOLS[name]} " if len(_SYMBOLS[name]) == 1 and not _SYMBOLS[name].isalpha() else _SYMBOLS[name]
        # Font, text and operator commands (\mathcal, \text, \log, \frac): keep what follows.
        return name if name in {"log", "ln", "exp", "sin", "cos", "tan", "max", "min", "det"} else ""

    text = _COMMAND.sub(command, math)
    text = _SCRIPT.sub("", text)  # e_{b} -> eb, 650^{+2}_{-1} -> 650+2-1
    text = text.replace("{", "").replace("}", "").replace("~", " ")
    return re.sub(r"\s+", " ", text).strip()


def flatten_math(text: str) -> str:
    """The text with each TeX math span replaced by its plain-text reading."""
    if "\\" not in text and "$" not in text:
        return text
    return _MATH.sub(lambda match: flatten_tex(next(group for group in match.groups() if group is not None)), text)
