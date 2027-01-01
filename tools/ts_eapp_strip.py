#!/usr/bin/env python3
"""Packaging-time TypeScript type stripper for EdgeC script ``.eapp`` apps.

The device only ever receives stripped single-file JavaScript inside a signed
``.eapp`` package.  This tool is deliberately self-contained (Python standard
library only, no Node/TypeScript dependency) and refuses TypeScript syntax that
would require a real transpiler instead of guessing.

Supported subset
----------------
* variable, parameter and return type annotations (simple, generic, object and
  function types; destructuring annotations on variables and parameters)
* ``interface`` declarations (removed)
* ``type`` aliases (removed, semicolon or newline terminated)
* ``import type`` statements (removed)
* ``as`` type assertions (including ``as const``)
* generic parameter lists on functions, classes and methods and generic type
  arguments on calls/``new`` when written without whitespace (``f<T>(x)``)
* class member modifiers ``readonly``, ``public``, ``private``, ``protected``
* optional parameters/members ``?`` and non-null assertions ``!``

Explicitly rejected (file:line reported, non-zero exit)
-------------------------------------------------------
* ``enum`` (including ``const enum``)
* ``namespace`` / ``module`` declarations (value-bearing namespaces)
* parameter properties (``constructor(private x: number)``)
* decorators (``@decorator``)
* ambient declarations (``declare ...``, ``declare module``)
* bare ``import`` / ``export`` statements (the output must be a single script;
  use ``import type`` only for type-only imports) and dynamic ``import(...)``
* ``implements``, ``abstract``, ``satisfies``, index signatures, ambient or
  overload function declarations without a body, and ``this`` parameters

Determinism: the output is the input text with the exact source spans of
removed type-level tokens deleted.  Running the tool twice on the same input
produces byte-identical output.

Usage: python3 tools/ts_eapp_strip.py [--output OUT] INPUT.ts [INPUT2.ts ...]
"""

from __future__ import annotations

import argparse
import sys
from dataclasses import dataclass


class StripError(Exception):
    """A TypeScript construct outside the supported subset."""

    def __init__(self, line: int, message: str):
        super().__init__(f"line {line}: {message}")
        self.line = line
        self.message = message


@dataclass(frozen=True)
class Token:
    kind: str
    text: str
    start: int
    end: int
    line: int


MULTI_PUNCT = (
    ">>>=", "===", "!==", "**=", ">>>", "<<=", ">>=", "&&=", "||=", "??=",
    "...", "=>", "?.", "??", "++", "--", "**", "==", "!=", "<=", ">=",
    "&&", "||", "<<", ">>", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
)
SINGLE_PUNCT = set("{}()[]<>+-*/%&|^!~?:;,=.@#")

KEYWORDS_BEFORE_REGEX = {
    "return", "throw", "case", "delete", "void", "typeof", "in",
    "instanceof", "new", "yield", "await", "else", "do",
}
REGEX_PREFIX_PUNCT = {
    "(", "[", "{", ",", ";", ":", "?", "=", "=>", "&&", "||", "??", "!",
    "~", "+", "-", "*", "%", "&", "|", "^", "<", ">", "<=", ">=", "==",
    "===", "!=", "!==", "+=", "-=", "*=", "/=", "%=", "&=", "|=", "^=",
    "**", "??=", "&&=", "||=", "++", "--",
}

BINARY_OPS = {
    "+", "-", "*", "/", "%", "**", "==", "===", "!=", "!==", "<", ">",
    "<=", ">=", "&&", "||", "??", "&", "|", "^", "<<", ">>", ">>>",
    "=", "+=", "-=", "*=", "/=", "%=", "**=", "&=", "|=", "^=", "<<=",
    ">>=", ">>>=", "&&=", "||=", "??=", "in", "instanceof",
}

# Tokens that continue an expression when they begin the next line.
ASI_CONTINUATION_START = {
    ".", "?.", "(", "[", ",", "?", ":", "+", "-", "*", "/", "%", "**",
    "==", "===", "!=", "!==", "<", ">", "<=", ">=", "&&", "||", "??", "&",
    "|", "^", "<<", ">>", ">>>", "=", "+=", "-=", "*=", "/=", "%=", "**=",
    "&=", "|=", "^=", "<<=", ">>=", ">>>=", "&&=", "||=", "??=", "in",
    "instanceof", "=>", "++", "--", "?", ".", "..",
}
# Tokens that continue an expression when they end the previous line.
ASI_CONTINUATION_END = {
    "+", "-", "*", "/", "%", "**", "==", "===", "!=", "!==", "<", ">",
    "<=", ">=", "&&", "||", "??", "&", "|", "^", "<<", ">>", ">>>", "=",
    "+=", "-=", "*=", "/=", "%=", "**=", "&=", "|=", "^=", "<<=", ">>=",
    ">>>=", "&&=", "||=", "??=", "in", "instanceof", "=>", ",", "(", "[",
    "{", ":", "?", "return", "throw", "case", "new", "typeof", "void",
    "delete", "await", "yield",
}
TYPE_CONTINUATION_END = {
    "|", "&", ",", ":", "<", "(", "[", "=", "=>", "?", "extends", "keyof",
    "typeof", "infer", "readonly",
}
IDENT_START = set("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_$")
IDENT_CHARS = IDENT_START | set("0123456789")


def _is_ident_start(ch: str) -> bool:
    return ch in IDENT_START


def _is_ident_char(ch: str) -> bool:
    return ch in IDENT_CHARS


def _scan_template(source: str, start: int) -> tuple[int, int]:
    """Return (end_index, newlines) for a template literal starting at ``start``."""
    n = len(source)
    i = start + 1
    newlines = 0
    expr_depth = 0
    while i < n:
        ch = source[i]
        if ch == "\n":
            newlines += 1
        if ch == "\\":
            if i + 1 < n and source[i + 1] == "\n":
                newlines += 1
            i += 2
            continue
        if expr_depth == 0:
            if ch == "`":
                return i + 1, newlines
            if ch == "$" and i + 1 < n and source[i + 1] == "{":
                expr_depth = 1
                i += 2
                continue
            i += 1
            continue
        # inside ${ ... }: skip nested strings/templates/comments and braces
        if ch in ("'", '"'):
            quote = ch
            i += 1
            while i < n:
                if source[i] == "\\":
                    i += 2
                    continue
                if source[i] == "\n":
                    newlines += 1
                if source[i] == quote:
                    i += 1
                    break
                i += 1
            continue
        if ch == "`":
            end, extra = _scan_template(source, i)
            newlines += extra
            i = end
            continue
        if ch == "/" and i + 1 < n and source[i + 1] == "/":
            i += 2
            while i < n and source[i] != "\n":
                i += 1
            continue
        if ch == "/" and i + 1 < n and source[i + 1] == "*":
            i += 2
            while i + 1 < n and not (source[i] == "*" and source[i + 1] == "/"):
                if source[i] == "\n":
                    newlines += 1
                i += 1
            i += 2
            continue
        if ch == "{":
            expr_depth += 1
        elif ch == "}":
            expr_depth -= 1
        i += 1
    return n, newlines


def tokenize(source: str) -> list[Token]:
    tokens: list[Token] = []
    n = len(source)
    i = 0
    line = 1
    if source.startswith("#!"):
        while i < n and source[i] != "\n":
            i += 1

    def prev_allows_regex() -> bool:
        if not tokens:
            return True
        prev = tokens[-1]
        if prev.kind == "punct":
            return prev.text in REGEX_PREFIX_PUNCT
        if prev.kind == "ident":
            return prev.text in KEYWORDS_BEFORE_REGEX
        return False

    while i < n:
        ch = source[i]
        if ch == "\n":
            line += 1
            i += 1
            continue
        if ch in " \t\r\f\v":
            i += 1
            continue
        if ch == "/" and i + 1 < n and source[i + 1] == "/":
            i += 2
            while i < n and source[i] != "\n":
                i += 1
            continue
        if ch == "/" and i + 1 < n and source[i + 1] == "*":
            i += 2
            while i + 1 < n and not (source[i] == "*" and source[i + 1] == "/"):
                if source[i] == "\n":
                    line += 1
                i += 1
            i += 2
            continue
        if ch in ("'", '"'):
            quote = ch
            start = i
            start_line = line
            i += 1
            while i < n:
                if source[i] == "\\":
                    if i + 1 < n and source[i + 1] == "\n":
                        line += 1
                    i += 2
                    continue
                if source[i] == "\n":
                    line += 1
                if source[i] == quote:
                    i += 1
                    break
                i += 1
            tokens.append(Token("string", source[start:i], start, i, start_line))
            continue
        if ch == "`":
            start = i
            start_line = line
            end, extra = _scan_template(source, i)
            line += extra
            i = end
            tokens.append(Token("template", source[start:end], start, end, start_line))
            continue
        if ch == "/" and prev_allows_regex():
            start = i
            start_line = line
            i += 1
            in_class = False
            while i < n:
                c = source[i]
                if c == "\\":
                    i += 2
                    continue
                if c == "\n":
                    line += 1
                    break
                if c == "[":
                    in_class = True
                elif c == "]":
                    in_class = False
                elif c == "/" and not in_class:
                    i += 1
                    break
                i += 1
            while i < n and _is_ident_char(source[i]):
                i += 1
            tokens.append(Token("regex", source[start:i], start, i, start_line))
            continue
        if ch.isdigit() or (
            ch == "." and i + 1 < n and source[i + 1].isdigit()
        ):
            start = i
            start_line = line
            if ch == "0" and i + 1 < n and source[i + 1] in "xXoObB":
                i += 2
                while i < n and (source[i].isalnum() or source[i] == "_"):
                    i += 1
            else:
                if ch == ".":
                    i += 1
                while i < n and (source[i].isdigit() or source[i] == "_"):
                    i += 1
                if i < n and source[i] == ".":
                    i += 1
                    while i < n and (source[i].isdigit() or source[i] == "_"):
                        i += 1
                if i < n and source[i] in "eE":
                    j = i + 1
                    if j < n and source[j] in "+-":
                        j += 1
                    if j < n and source[j].isdigit():
                        i = j
                        while i < n and (source[i].isdigit() or source[i] == "_"):
                            i += 1
                if i < n and source[i] == "n":
                    i += 1
            tokens.append(Token("number", source[start:i], start, i, start_line))
            continue
        if _is_ident_start(ch) or ch == "\\":
            start = i
            start_line = line
            while i < n and (_is_ident_char(source[i]) or source[i] == "\\"):
                i += 1
            tokens.append(Token("ident", source[start:i], start, i, start_line))
            continue
        matched = None
        for punct in MULTI_PUNCT:
            if source.startswith(punct, i):
                matched = punct
                break
        if matched is not None:
            tokens.append(Token("punct", matched, i, i + len(matched), line))
            i += len(matched)
            continue
        if ch in SINGLE_PUNCT:
            tokens.append(Token("punct", ch, i, i + 1, line))
            i += 1
            continue
        # Unknown character: keep as its own punctuation token so it is never
        # silently deleted; the JS engine will report it if it survives.
        tokens.append(Token("punct", ch, i, i + 1, line))
        i += 1
    return tokens


class Stripper:
    def __init__(self, source: str):
        self.source = source
        self.tokens = tokenize(source)
        self.n = len(self.tokens)
        self.i = 0
        self.drop: set[int] = set()

    # ---- token helpers -------------------------------------------------
    def at_end(self) -> bool:
        return self.i >= self.n

    def text(self, offset: int = 0) -> str:
        idx = self.i + offset
        if 0 <= idx < self.n:
            return self.tokens[idx].text
        return ""

    def kind(self, offset: int = 0) -> str:
        idx = self.i + offset
        if 0 <= idx < self.n:
            return self.tokens[idx].kind
        return ""

    def line(self, offset: int = 0) -> int:
        idx = self.i + offset
        if 0 <= idx < self.n:
            return self.tokens[idx].line
        if self.n:
            return self.tokens[-1].line
        return 1

    def advance(self) -> int:
        idx = self.i
        if idx < self.n:
            self.i += 1
        return idx

    def keep(self) -> int:
        return self.advance()

    def drop_one(self) -> int:
        idx = self.advance()
        if idx < self.n:
            self.drop.add(idx)
        return idx

    def drop_range(self, start: int, end: int) -> None:
        for idx in range(max(0, start), min(end, self.n)):
            self.drop.add(idx)

    def error(self, message: str, offset: int = 0) -> None:
        raise StripError(self.line(offset), message)

    def expect_keep(self, text: str) -> None:
        if self.text() == text:
            self.keep()
            return
        self.error(f"expected '{text}' but found '{self.text() or '<eof>'}'")

    def _matching(self, index: int) -> int | None:
        if index < 0 or index >= self.n:
            return None
        open_text = self.tokens[index].text
        pairs = {"(": ")", "[": "]", "{": "}"}
        if open_text not in pairs:
            return None
        close_text = pairs[open_text]
        depth = 0
        for j in range(index, self.n):
            text = self.tokens[j].text
            if text == open_text:
                depth += 1
            elif text == close_text:
                depth -= 1
                if depth == 0:
                    return j
            elif text in ("(", "[", "{", ")", "]", "}"):
                # all delimiters share the stack only when they match; for
                # finding a matching pair of one kind nested same-kind is
                # enough because valid source nests delimiters properly.
                pass
        return None

    def _asi_break(self, prev_idx: int) -> bool:
        if self.i >= self.n or prev_idx < 0 or prev_idx >= self.n:
            return False
        cur = self.tokens[self.i]
        prev = self.tokens[prev_idx]
        if cur.line <= prev.line:
            return False
        if cur.text in ASI_CONTINUATION_START:
            return False
        if prev.text in ASI_CONTINUATION_END:
            return False
        return True

    def _adjacent(self, a: int, b: int) -> bool:
        if a < 0 or b < 0 or a >= self.n or b >= self.n:
            return False
        return self.tokens[a].end == self.tokens[b].start

    def _looks_like_type_angle(self, index: int) -> bool:
        if index < 0 or index >= self.n or self.tokens[index].text != "<":
            return False
        if index == 0:
            return False
        prev = self.tokens[index - 1]
        if prev.kind != "ident" and prev.text not in (")", "]"):
            return False
        if not self._adjacent(index - 1, index):
            return False
        if index + 1 >= self.n:
            return False
        if not self._adjacent(index, index + 1):
            return False
        return True

    def _angle_end(self, index: int) -> int | None:
        """Return index just after the matching '>' for a '<' at index."""
        if index < 0 or index >= self.n or self.tokens[index].text != "<":
            return None
        depth = 0
        j = index
        while j < self.n:
            text = self.tokens[j].text
            if text == "<":
                depth += 1
            elif text in (">", ">>", ">>>"):
                depth -= len(text)
                if depth <= 0:
                    return j + 1
            j += 1
        return None

    def _consume_balanced_angles(self) -> None:
        if self.text() != "<":
            return
        start_line = self.line()
        depth = 0
        while not self.at_end():
            text = self.text()
            if text == "<":
                depth += 1
                self.drop_one()
                continue
            if text in (">", ">>", ">>>"):
                depth -= len(text)
                self.drop_one()
                if depth <= 0:
                    return
                continue
            self.drop_one()
        raise StripError(start_line, "unterminated generic parameter list")

    def _consume_type(
        self,
        stops: set[str],
        allow_newline_stop: bool = False,
        open_brace_is_type: bool = False,
    ) -> None:
        paren = bracket = brace = angle = 0
        consumed = 0
        prev_text: str | None = None
        prev_line = self.line()
        while not self.at_end():
            text = self.text()
            at_base = paren == 0 and bracket == 0 and brace == 0 and angle == 0
            if at_base:
                if text in stops:
                    break
                if (
                    allow_newline_stop
                    and consumed > 0
                    and self.line() > prev_line
                    and prev_text not in TYPE_CONTINUATION_END
                    and text not in ("|", "&", "extends", "?")
                ):
                    break
            if text == "(":
                paren += 1
                self.drop_one()
            elif text == ")":
                if paren == 0:
                    break
                paren -= 1
                self.drop_one()
            elif text == "[":
                bracket += 1
                self.drop_one()
            elif text == "]":
                if bracket == 0:
                    break
                bracket -= 1
                self.drop_one()
            elif text == "{":
                if (
                    at_base
                    and open_brace_is_type
                    and text in stops
                    and (
                        consumed == 0
                        or prev_text in ("|", "&", "<", "(", ",", ":", "=>", "[", "?")
                    )
                ):
                    brace += 1
                    self.drop_one()
                elif at_base and text in stops:
                    break
                else:
                    brace += 1
                    self.drop_one()
            elif text == "}":
                if brace == 0:
                    break
                brace -= 1
                self.drop_one()
            elif text == "<":
                if at_base and not self._looks_like_type_angle(self.i):
                    if "<" in stops:
                        break
                    # A stray angle bracket in a type position cannot be a
                    # comparison; stop here so a syntax error stays visible.
                    break
                angle += 1
                self.drop_one()
            elif text in (">", ">>", ">>>"):
                if angle == 0:
                    break
                angle = max(0, angle - len(text))
                self.drop_one()
            else:
                self.drop_one()
            consumed += 1
            prev_text = text
            prev_line = self.tokens[self.i - 1].line

    def _consume_as_type(self, expr_stops: set[str]) -> None:
        self.drop_one()  # 'as'
        stops = set(expr_stops) | {
            ";", ",", ")", "]", "}", "?", ":", "+", "-", "*", "/", "%",
            "**", "==", "===", "!=", "!==", "<=", ">=", "&&", "||", "??",
            "=", "+=", "-=", "*=", "/=", "%=", "**=", "&=", "|=", "^=",
            "<<=", ">>=", ">>>=", "&&=", "||=", "??=", "alert",
        }
        stops.discard("|")
        stops.discard("&")
        self._consume_type(stops, allow_newline_stop=True)

    # ---- declarations --------------------------------------------------
    def _skip_interface(self) -> None:
        start_line = self.line()
        self.drop_one()  # interface
        if self.kind() != "ident":
            raise StripError(start_line, "expected interface name")
        self.drop_one()
        brace = None
        while not self.at_end():
            if self.text() == "{":
                brace = self.i
                break
            if self.text() == ";":
                self.error("interface declaration is missing a body")
            self.drop_one()
        if brace is None:
            raise StripError(start_line, "unterminated interface declaration")
        close = self._matching(brace)
        if close is None:
            raise StripError(start_line, "unterminated interface body")
        self.drop_range(self.i, close + 1)
        self.i = close + 1

    def _skip_type_alias(self) -> None:
        start_line = self.line()
        self.drop_one()  # type
        paren = bracket = brace = angle = 0
        prev_text = "type"
        prev_line = self.line()
        while not self.at_end():
            text = self.text()
            at_base = paren == 0 and bracket == 0 and brace == 0 and angle == 0
            if at_base and text == ";":
                self.drop_one()
                return
            if (
                at_base
                and self.line() > prev_line
                and prev_text not in TYPE_CONTINUATION_END
                and text not in ("|", "&", "extends", "?")
            ):
                return
            if text == "(":
                paren += 1
            elif text == ")":
                paren = max(0, paren - 1)
            elif text == "[":
                bracket += 1
            elif text == "]":
                bracket = max(0, bracket - 1)
            elif text == "{":
                brace += 1
            elif text == "}":
                brace = max(0, brace - 1)
            elif text == "<":
                angle += 1
            elif text in (">", ">>", ">>>"):
                angle = max(0, angle - len(text))
            prev_text = text
            prev_line = self.line()
            self.drop_one()
        if paren or bracket or brace or angle:
            raise StripError(start_line, "unterminated type alias")

    def _skip_import_type(self) -> None:
        start_line = self.line()
        self.drop_one()  # import
        if self.text() != "type":
            raise StripError(start_line, "expected 'type' after 'import'")
        self.drop_one()
        brace = 0
        seen_string = False
        while not self.at_end():
            text = self.text()
            if brace == 0 and text == ";":
                self.drop_one()
                return
            if brace == 0 and seen_string and self.line() > self.tokens[self.i - 1].line:
                return
            if text == "{":
                brace += 1
            elif text == "}":
                brace = max(0, brace - 1)
            if brace == 0 and self.kind() == "string":
                seen_string = True
            self.drop_one()
        if brace:
            raise StripError(start_line, "unterminated import type statement")

    def _parse_param_list(self, is_constructor: bool = False) -> None:
        self.expect_keep("(")
        while not self.at_end():
            if self.text() == ")":
                self.keep()
                return
            if self.text() == ",":
                self.keep()
                continue
            if self.text() == "...":
                self.keep()
                continue
            if self.text() in ("public", "private", "protected", "readonly", "override"):
                self.error(
                    f"parameter property '{self.text()}' (constructor modifier) "
                    "requires transpilation"
                )
            if self.kind() == "ident" or self.text() in ("this",):
                if self.text() == "this":
                    self.error("'this' parameter annotation is not supported")
                self.keep()
            elif self.text() in ("{", "["):
                close = self._matching(self.i)
                if close is None:
                    self.error("unterminated destructuring parameter")
                self.i = close + 1  # keep the whole pattern verbatim
            else:
                self.error(f"unexpected token '{self.text()}' in parameter list")
            if self.text() == "?":
                self.drop_one()
            if self.text() == ":":
                self.drop_one()
                self._consume_type({",", ")", "=", ";"})
            if self.text() == "=":
                self.keep()
                self._parse_expression({",", ")"})
            if self.text() == ",":
                self.keep()
                continue
            if self.text() == ")":
                self.keep()
                return
            if self.at_end():
                break
            # Consume an unexpected token to avoid an infinite loop; the JS
            # engine will still reject malformed output.
            self.keep()
        self.error("unterminated parameter list")

    def _parse_function(self) -> None:
        if self.text() == "async":
            self.keep()
        self.expect_keep("function")
        if self.text() == "*":
            self.keep()
        if self.kind() == "ident":
            self.keep()
        if self.text() == "<":
            self._consume_balanced_angles()
        if self.text() != "(":
            self.error("function declaration is missing a parameter list")
        self._parse_param_list(False)
        if self.text() == ":":
            self.drop_one()
            self._consume_type({"{", ";"}, open_brace_is_type=True)
        if self.text() == "{":
            self._parse_block()
        elif self.text() == ";":
            self.error(
                "function overload/ambient declaration without a body is not supported"
            )
        else:
            self.error(
                f"function declaration is missing a body (found '{self.text() or '<eof>'}')"
            )

    def _parse_class(self) -> None:
        self.expect_keep("class")
        if self.kind() == "ident":
            self.keep()
        if self.text() == "<":
            self._consume_balanced_angles()
        if self.text() == "extends":
            self.keep()
            self._parse_expression({"implements", "{"})
        if self.text() == "implements":
            self.error("'implements' clause requires transpilation; remove it")
        if self.text() != "{":
            self.error("class declaration is missing a body")
        self.keep()
        self._parse_class_body()

    def _parse_class_body(self) -> None:
        while not self.at_end():
            if self.text() == "}":
                self.keep()
                return
            if self.text() == ";":
                self.keep()
                continue
            if self.text() == "@":
                self.error("decorators are not supported")
            # modifiers
            while self.text() in (
                "public", "private", "protected", "readonly", "static",
                "abstract", "declare", "override", "accessor",
            ):
                text = self.text()
                if text in ("public", "private", "protected", "readonly"):
                    self.drop_one()
                elif text == "static":
                    self.keep()
                else:
                    self.error(
                        f"class modifier '{text}' requires transpilation"
                    )
            if self.text() == "@":
                self.error("decorators are not supported")
            # async / get / set as method modifiers only when not member names
            while self.text() in ("async", "get", "set"):
                nxt = self.text(1)
                if nxt in (":", "?", "!", "=", ";", "(", "<", "}", ")", ","):
                    break
                if not nxt:
                    break
                self.keep()
            if self.text() == "*":
                self.keep()
            if self.text() == "[":
                close = self._matching(self.i)
                if close is None:
                    self.error("unterminated computed member name")
                depth = 0
                for j in range(self.i + 1, close):
                    text = self.tokens[j].text
                    if text in ("(", "[", "{"):
                        depth += 1
                    elif text in (")", "]", "}"):
                        depth -= 1
                    elif text == ":" and depth == 0:
                        self.error(
                            "class index signatures require transpilation"
                        )
                self.keep()
                self._parse_expression({"]"})
                self.keep()
                name = "computed"
            elif self.kind() in ("ident", "string", "number"):
                name = self.text()
                self.keep()
            elif self.text() == "#":
                self.keep()
                name = self.text() or "private"
                if self.kind() == "ident":
                    self.keep()
            else:
                self.error(f"unexpected token '{self.text()}' in class body")
            if self.text() == "?":
                self.drop_one()
            if self.text() == "!":
                self.drop_one()
            if self.text() == "<":
                self._consume_balanced_angles()
            if self.text() == "(":
                self._parse_param_list(name == "constructor")
                if self.text() == ":":
                    self.drop_one()
                    self._consume_type({"{", ";"}, open_brace_is_type=True)
                if self.text() == "{":
                    self._parse_block()
                elif self.text() == ";":
                    self.keep()
                continue
            if self.text() == ":":
                self.drop_one()
                self._consume_type({"=", ";", "}"}, allow_newline_stop=True)
            if self.text() == "=":
                self.keep()
                self._parse_expression({";", "}"})
            if self.text() == ";":
                self.keep()
        self.error("unterminated class body")

    def _parse_var_decl(self, in_for: bool = False) -> None:
        self.keep()  # const / let / var
        if self.text() == "enum":
            self.error("enum declarations require transpilation")
        while not self.at_end():
            if self.text() in ("{", "["):
                close = self._matching(self.i)
                if close is None:
                    self.error("unterminated destructuring pattern")
                self.i = close + 1
            elif self.kind() == "ident":
                self.keep()
            else:
                break
            if self.text() == "!" and self.text(1) in (":", "=", ";", ",", ")"):
                self.drop_one()
            if self.text() == "?":
                self.drop_one()
            if self.text() == ":":
                self.drop_one()
                self._consume_type(
                    {"=", ",", ";", ")", "in", "of"}, allow_newline_stop=True
                )
            if self.text() == "=":
                self.keep()
                self._parse_expression({",", ";", ")", "in", "of"})
            if self.text() == ",":
                self.keep()
                continue
            break
        if not in_for and self.text() == ";":
            self.keep()

    def _parse_block(self) -> None:
        self.expect_keep("{")
        while not self.at_end() and self.text() != "}":
            self._parse_statement()
        if self.text() != "}":
            self.error("unterminated block")
        self.keep()

    def _parse_statement(self) -> None:
        if self.at_end():
            return
        text = self.text()
        if text == "}" or text == ")":
            return
        if text == ";":
            self.keep()
            return
        if text == "{":
            self._parse_block()
            return
        if text == "@":
            self.error("decorators are not supported")
        if text == "import":
            if self.text(1) == "type" and self.kind(1) == "ident":
                self._skip_import_type()
                return
            self.error(
                "bare import is not supported; the script must be a single file "
                "(only 'import type' is stripped)"
            )
        if text == "export":
            self.error(
                "bare export is not supported; the script must be a single file"
            )
        if text == "declare":
            self.error("ambient 'declare' declarations are not supported")
        if text == "enum":
            self.error("enum declarations require transpilation")
        if text in ("namespace", "module"):
            nxt_kind = self.kind(1)
            nxt_text = self.text(1)
            if nxt_text == "{":
                self.error(f"'{text}' declarations require transpilation")
            if nxt_kind in ("ident", "string"):
                self.error(f"'{text}' declarations require transpilation")
        if text == "interface" and self.kind(1) == "ident":
            self._skip_interface()
            return
        if (
            text == "type"
            and self.kind(1) == "ident"
            and self.text(2) in ("=", "<")
        ):
            self._skip_type_alias()
            return
        if text == "abstract" and self.text(1) == "class":
            self.error("abstract classes require transpilation")
        if text == "async" and self.text(1) == "function":
            self._parse_function()
            return
        if text == "function":
            self._parse_function()
            return
        if text == "class":
            self._parse_class()
            return
        if text in ("const", "let", "var"):
            if self.text(1) == "enum":
                self.error("enum declarations require transpilation")
            self._parse_var_decl(False)
            return
        if text == "if":
            self.keep()
            self.expect_keep("(")
            self._parse_expression({")"})
            self.expect_keep(")")
            self._parse_statement()
            if self.text() == "else":
                self.keep()
                self._parse_statement()
            return
        if text == "while":
            self.keep()
            self.expect_keep("(")
            self._parse_expression({")"})
            self.expect_keep(")")
            self._parse_statement()
            return
        if text == "do":
            self.keep()
            self._parse_statement()
            if self.text() == "while":
                self.keep()
                self.expect_keep("(")
                self._parse_expression({")"})
                self.expect_keep(")")
                if self.text() == ";":
                    self.keep()
            return
        if text == "for":
            self.keep()
            self.expect_keep("(")
            if self.text() in ("const", "let", "var"):
                self._parse_var_decl(True)
            elif self.text() != ";":
                self._parse_expression({";", ")", "in", "of"})
            if self.text() in ("in", "of"):
                self.keep()
                self._parse_expression({")"})
            elif self.text() == ";":
                self.keep()
                if self.text() != ";":
                    self._parse_expression({";", ")"})
                if self.text() == ";":
                    self.keep()
                    if self.text() != ")":
                        self._parse_expression({")"})
            self.expect_keep(")")
            self._parse_statement()
            return
        if text == "return" or text == "throw":
            self.keep()
            if (
                not self.at_end()
                and self.text() not in (";", "}")
                and self.line() == self.tokens[self.i - 1].line
            ):
                self._parse_expression({";", "}"})
            if self.text() == ";":
                self.keep()
            return
        if text in ("break", "continue"):
            self.keep()
            if (
                self.kind() == "ident"
                and self.line() == self.tokens[self.i - 1].line
            ):
                self.keep()
            if self.text() == ";":
                self.keep()
            return
        if text == "debugger":
            self.keep()
            if self.text() == ";":
                self.keep()
            return
        if text == "switch":
            self.keep()
            self.expect_keep("(")
            self._parse_expression({")"})
            self.expect_keep(")")
            self.expect_keep("{")
            while not self.at_end() and self.text() != "}":
                if self.text() == "case":
                    self.keep()
                    self._parse_expression({":"})
                    self.expect_keep(":")
                    continue
                if self.text() == "default":
                    self.keep()
                    self.expect_keep(":")
                    continue
                self._parse_statement()
            self.expect_keep("}")
            return
        if text == "try":
            self.keep()
            self._parse_block()
            if self.text() == "catch":
                self.keep()
                if self.text() == "(":
                    self.keep()
                    if self.kind() == "ident":
                        self.keep()
                    if self.text() == ":":
                        self.drop_one()
                        self._consume_type({")"})
                    self.expect_keep(")")
                self._parse_block()
            if self.text() == "finally":
                self.keep()
                self._parse_block()
            return
        if text == "with":
            self.keep()
            self.expect_keep("(")
            self._parse_expression({")"})
            self.expect_keep(")")
            self._parse_statement()
            return
        if text == "else":
            return
        # labelled statement
        if self.kind() == "ident" and self.text(1) == ":":
            self.keep()
            self.keep()
            self._parse_statement()
            return
        self._parse_expression({";", "}"})
        if self.text() == ";":
            self.keep()

    # ---- expressions ---------------------------------------------------
    def _arrow_after_paren(self, close_idx: int) -> bool:
        j = close_idx + 1
        if j >= self.n:
            return False
        if self.tokens[j].text == "=>":
            return True
        if self.tokens[j].text != ":":
            return False
        j += 1
        paren = bracket = brace = angle = 0
        while j < self.n:
            text = self.tokens[j].text
            at_base = paren == 0 and bracket == 0 and brace == 0 and angle == 0
            if at_base and text == "=>":
                return True
            if at_base and text in (";", ",", ")", "]"):
                return False
            if text == "(":
                paren += 1
            elif text == ")":
                paren = max(0, paren - 1)
            elif text == "[":
                bracket += 1
            elif text == "]":
                bracket = max(0, bracket - 1)
            elif text == "{":
                brace += 1
            elif text == "}":
                brace = max(0, brace - 1)
            elif text == "<":
                angle += 1
            elif text in (">", ">>", ">>>"):
                angle = max(0, angle - len(text))
            j += 1
        return False

    def _generic_call_end(self, index: int) -> int | None:
        """If tokens[index:] start a generic call f<T>(, return end of params."""
        if not self._looks_like_type_angle(index):
            return None
        end = self._angle_end(index)
        if end is None or end >= self.n:
            return None
        if self.tokens[end].text != "(":
            return None
        allowed_punct = {
            ",", ".", "|", "&", "[", "]", "{", "}", ":", "?", "(", ")",
            "=>", "<", ">>", ">", ">>>", "...",
        }
        for j in range(index + 1, end - 1):
            tok = self.tokens[j]
            if tok.kind in ("ident", "number", "string"):
                continue
            if tok.kind == "punct" and tok.text in allowed_punct:
                if tok.text == "!" or tok.text == "=":
                    return None
                continue
            return None
        return end

    def _parse_generic_arrow(self, stops: set[str]) -> bool:
        end = self._angle_end(self.i)
        if end is None or end >= self.n or self.tokens[end].text != "(":
            return False
        close = self._matching(end)
        if close is None or not self._arrow_after_paren(close):
            return False
        self._consume_balanced_angles()
        self._parse_param_list(False)
        if self.text() == ":":
            self.drop_one()
            self._consume_type({"=>"})
        if self.text() != "=>":
            self.error("expected '=>' in arrow function")
        self.keep()
        self._parse_arrow_body(stops)
        return True

    def _parse_arrow_body(self, stops: set[str]) -> None:
        if self.text() == "{":
            self._parse_block()
        else:
            self._parse_expression(stops)

    def _parse_object_literal(self, stops: set[str]) -> None:
        self.expect_keep("{")
        while not self.at_end():
            if self.text() == "}":
                self.keep()
                return
            if self.text() == ",":
                self.keep()
                continue
            if self.text() == "...":
                self.keep()
                self._parse_expression({",", "}"})
                continue
            while self.text() in ("async", "get", "set"):
                nxt = self.text(1)
                if nxt in (":", ",", "}", "(", "=", "<", "?", "!", ")"):
                    break
                if not nxt:
                    break
                self.keep()
            if self.text() == "*":
                self.keep()
            if self.text() == "[":
                self.keep()
                self._parse_expression({"]"})
                self.keep()
            elif self.kind() in ("ident", "string", "number"):
                self.keep()
            else:
                self.keep()
                continue
            if self.text() == "<":
                self._consume_balanced_angles()
            if self.text() == "(":
                self._parse_param_list(False)
                if self.text() == ":":
                    self.drop_one()
                    self._consume_type({"{", ","}, open_brace_is_type=True)
                if self.text() == "{":
                    self._parse_block()
                continue
            if self.text() == ":":
                self.keep()
                self._parse_expression({",", "}"})
                continue
            if self.text() == "?":
                self.drop_one()
            if self.text() == ",":
                self.keep()
        self.error("unterminated object literal")

    def _parse_call_args(self) -> None:
        self.expect_keep("(")
        while not self.at_end():
            if self.text() == ")":
                self.keep()
                return
            if self.text() == ",":
                self.keep()
                continue
            if self.text() == "...":
                self.keep()
            self._parse_expression({",", ")"})
            if self.text() == ",":
                self.keep()
        self.error("unterminated call arguments")

    def _parse_postfix(self, stops: set[str]) -> None:
        while not self.at_end():
            text = self.text()
            if text in (".", "?."):
                self.keep()
                if self.text() == "#":
                    self.keep()
                if self.kind() in ("ident", "string", "number"):
                    self.keep()
                continue
            if text == "[":
                self.keep()
                self._parse_expression({"]"})
                self.keep()
                continue
            if text == "(":
                self._parse_call_args()
                continue
            if text == "!":
                prev_idx = self.i - 1
                same_line = prev_idx >= 0 and self.line() == self.tokens[prev_idx].line
                nxt = self.text(1)
                postfix_next = nxt in (".", "?.", "[", "(") and self.line(1) == self.line()
                if same_line or postfix_next:
                    self.drop_one()
                    continue
                break
            if text == "<":
                end = self._generic_call_end(self.i)
                if end is not None:
                    self.drop_range(self.i, end)
                    self.i = end
                    continue
            if self.kind() == "template":
                self.keep()
                continue
            if text in ("++", "--"):
                self.keep()
                continue
            break

    def _parse_primary(self, stops: set[str]) -> None:
        if self.at_end():
            return
        text = self.text()
        if text == "<":
            if self._parse_generic_arrow(stops):
                return
            self.keep()
            return
        if text == "(":
            close = self._matching(self.i)
            if close is not None and self._arrow_after_paren(close):
                self._parse_param_list(False)
                if self.text() == ":":
                    self.drop_one()
                    self._consume_type({"=>"})
                if self.text() != "=>":
                    self.error("expected '=>' in arrow function")
                self.keep()
                self._parse_arrow_body(stops)
                return
            self.keep()
            self._parse_expression({")"})
            self.expect_keep(")")
            return
        if text == "[":
            self.keep()
            while not self.at_end() and self.text() != "]":
                if self.text() == ",":
                    self.keep()
                    continue
                if self.text() == "...":
                    self.keep()
                self._parse_expression({",", "]"})
                if self.text() == ",":
                    self.keep()
            self.expect_keep("]")
            return
        if text == "{":
            self._parse_object_literal(stops)
            return
        if text == "function":
            self._parse_function()
            return
        if text == "class":
            self._parse_class()
            return
        if text == "import":
            self.error(
                "bare/dynamic import is not supported; the script must be a "
                "single file (only 'import type' is stripped)"
            )
        if text == "export":
            self.error("bare export is not supported; the script must be a single file")
        if text == "async":
            nxt = self.text(1)
            if nxt == "function":
                self.keep()
                self._parse_function()
                return
            if self.kind(1) == "ident" and self.text(2) == "=>":
                self.keep()
                self.keep()
                self.keep()
                self._parse_arrow_body(stops)
                return
            if nxt == "(":
                close = self._matching(self.i + 1)
                if close is not None and self._arrow_after_paren(close):
                    self.keep()
                    self._parse_param_list(False)
                    if self.text() == ":":
                        self.drop_one()
                        self._consume_type({"=>"})
                    if self.text() != "=>":
                        self.error("expected '=>' in arrow function")
                    self.keep()
                    self._parse_arrow_body(stops)
                    return
            if nxt == "<":
                self.keep()
                if self._parse_generic_arrow(stops):
                    return
                return
            self.keep()
            return
        if self.kind() == "ident" and self.text(1) == "=>":
            self.keep()
            self.keep()
            self._parse_arrow_body(stops)
            return
        if self.kind() in ("ident", "number", "string", "template", "regex"):
            self.keep()
            return
        if text in ("...",):
            self.keep()
            self._parse_primary(stops)
            return
        if text in (")", "]", "}", ";", ",", ":"):
            return
        self.keep()

    def _parse_unary(self, stops: set[str]) -> None:
        if self.at_end():
            return
        text = self.text()
        if text in ("!", "~", "+", "-", "typeof", "void", "delete", "await",
                    "yield", "new", "++", "--"):
            self.keep()
            if text == "yield" and self.text() == "*":
                self.keep()
            self._parse_unary(stops)
            return
        self._parse_primary(stops)
        self._parse_postfix(stops)

    def _parse_expression(self, stops: set[str]) -> None:
        self._parse_unary(stops)
        prev_idx = self.i - 1
        while not self.at_end():
            text = self.text()
            if text in stops:
                break
            if self._asi_break(prev_idx):
                break
            if text == "as" and self.kind() == "ident":
                self._consume_as_type(stops)
                prev_idx = self.i - 1
                continue
            if text == "satisfies":
                self.error("'satisfies' is not supported; remove it or use 'as'")
            if text == "?":
                self.keep()
                self._parse_expression(set(stops) | {":"})
                if self.text() == ":":
                    self.keep()
                    self._parse_expression(stops)
                prev_idx = self.i - 1
                continue
            if text == ":":
                break
            if text in BINARY_OPS or (text == "," and "," not in stops):
                self.keep()
                self._parse_unary(stops)
                prev_idx = self.i - 1
                continue
            if self.kind() == "template":
                self.keep()
                prev_idx = self.i - 1
                continue
            break

    # ---- entry ---------------------------------------------------------
    def strip(self) -> str:
        while not self.at_end():
            self._parse_statement()
        if not self.drop:
            return self.source
        chunks = []
        cursor = 0
        for idx in sorted(self.drop):
            tok = self.tokens[idx]
            if tok.start < cursor:
                continue
            chunks.append(self.source[cursor:tok.start])
            cursor = tok.end
        chunks.append(self.source[cursor:])
        return "".join(chunks)


def strip_types(source: str, filename: str = "<input>") -> str:
    """Strip supported TypeScript syntax from ``source`` or raise StripError."""
    del filename
    return Stripper(source).strip()


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("inputs", nargs="+", help="TypeScript source file(s)")
    parser.add_argument("--output", help="write output here (single input only)")
    args = parser.parse_args(argv)
    if args.output and len(args.inputs) != 1:
        parser.error("--output requires exactly one input file")
    ok = True
    for path in args.inputs:
        try:
            with open(path, "r", encoding="utf-8") as handle:
                source = handle.read()
            output = strip_types(source, path)
        except StripError as exc:
            print(f"{path}:{exc.line}: error: {exc.message}", file=sys.stderr)
            ok = False
            continue
        except OSError as exc:
            print(f"{path}:0: error: {exc}", file=sys.stderr)
            ok = False
            continue
        if args.output:
            with open(args.output, "w", encoding="utf-8", newline="") as handle:
                handle.write(output)
        else:
            sys.stdout.write(output)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
