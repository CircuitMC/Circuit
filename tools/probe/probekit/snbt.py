# SPDX-License-Identifier: AGPL-3.0-only
"""Reads the text that `data get` prints into plain Python values. Numbers lose their type, 1b is 1."""
import re

_NUMBER = re.compile(r"[-+]?(?:\d+\.?\d*|\.\d+)(?:[eE][-+]?\d+)?[bBsSlLfFdD]?$")


def read(text):
    value, end = _value(text, _space(text, 0))
    if _space(text, end) != len(text):
        raise ValueError(f"text after the value: {text[end:end + 40]!r}")
    return value


def answer(lines, default=None):
    """The value in the answer of `data get`, or `default` when there is none."""
    text = " ".join(lines)
    match = re.search(r"has the following (?:entity data|block data|contents): ", text)
    return read(text[match.end():]) if match else default


def _space(text, at):
    while at < len(text) and text[at] in " \n\t":
        at += 1
    return at


def _quoted(text, at):
    quote, start, parts = text[at], at + 1, []
    at += 1
    while text[at] != quote:
        if text[at] == "\\":
            parts.append(text[start:at] + text[at + 1])
            at += 2
            start = at
        else:
            at += 1
    return "".join(parts) + text[start:at], at + 1


def _value(text, at):
    kind = text[at]
    if kind in "\"'":
        return _quoted(text, at)
    if kind == "{":
        result, at = {}, _space(text, at + 1)
        while text[at] != "}":
            if text[at] in "\"'":
                key, at = _quoted(text, at)
            else:
                end = text.index(":", at)
                key, at = text[at:end].strip(), end
            at = _space(text, at) + 1
            result[key], at = _value(text, _space(text, at))
            at = _space(text, at)
            if text[at] == ",":
                at = _space(text, at + 1)
        return result, at + 1
    if kind == "[":
        result, at = [], _space(text, at + 1)
        if text[at:at + 2] in ("B;", "I;", "L;"):
            at = _space(text, at + 2)
        while text[at] != "]":
            item, at = _value(text, at)
            result.append(item)
            at = _space(text, at)
            if text[at] == ",":
                at = _space(text, at + 1)
        return result, at + 1
    end = at
    while end < len(text) and text[end] not in ",]} \n\t":
        end += 1
    word = text[at:end]
    if _NUMBER.match(word):
        plain = word.rstrip("bBsSlLfFdD")
        return float(plain) if any(sign in plain for sign in ".eE") or word[-1] in "fFdD" else int(plain), end
    return {"true": 1, "false": 0}.get(word, word), end
