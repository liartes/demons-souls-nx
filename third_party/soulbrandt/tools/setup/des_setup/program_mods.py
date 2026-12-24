"""Mods that change the program's own code: the reader for RPCS3's patch.yml
(version 1.2), a port of the runtime's ps3recomp/runtime/patch/ppu_patch.cpp.

What it does, as the runtime does it: reads the program ELF (its RPCS3 key, the
loaded ranges, the code ranges, the SPU programs inside it), reads the patch
files with a small reader for the part of YAML those files use, picks the
patches for the game as RPCS3 picks them (its key, "Games", one patch per
"Group"), and checks each patch write by write. A patch is applied whole or
left out, with the first reason.

What differs from the runtime: a write into the program's code is allowed here
(that is what these mods are for; the patch is marked `code`), and nothing is
written to memory: `pick` returns the patches in the order they apply, and
`patched_copy` writes the fine ones into a copy of the ELF file.

The reader works on bytes, as the C++ does: the text is turned into UTF-8 and
read as latin-1, so each character in a Node is one byte. `_u` turns such a
text back into a string for the reasons.
"""
import hashlib
import re
import struct

MAGIC = b"\x7fELF"


class PatchFileError(Exception):
    """A patch file that can't be read: the line it stopped at, and why."""

    def __init__(self, line, reason):
        Exception.__init__(self, ("line %d: %s" % (line, reason)) if line else reason)
        self.line = line
        self.reason = reason


def _u(s):
    try:
        return s.encode("latin-1").decode("utf-8", "replace")
    except UnicodeEncodeError:
        return s


def hex32(v):
    return "0x%08X" % v


# ---- the program --------------------------------------------------------------

class Program:
    """What a patch may touch. Ranges are (start, end), end not included."""

    def __init__(self):
        self.key = ""
        self.loaded = []     # the segments in memory
        self.code = []       # the executable sections (else the executable segments)
        self.spu = []        # SPU programs (their ELF images) inside the loaded segments
        self.segments = []   # (vaddr, file offset, filesz, memsz), to write into a copy of the file


def _be16(b, at):
    return struct.unpack_from(">H", b, at)[0]


def _be32(b, at):
    return struct.unpack_from(">I", b, at)[0]


def _be64(b, at):
    return struct.unpack_from(">Q", b, at)[0]


def _spu_image(b, p, avail):
    """The size of the SPU program's ELF image at b[p:] (`avail` bytes there), as
    spu_elf_image_size measures one (its headers, segments and sections); 0 when
    there is none (a 32-bit big-endian ELF for the SPU, e_machine 23)."""
    if avail < 52 or b[p:p + 4] != MAGIC or b[p + 4] != 1 or b[p + 5] != 2 or _be16(b, p + 18) != 23:
        return 0
    phoff, shoff = _be32(b, p + 28), _be32(b, p + 32)
    phentsize, phnum, shentsize, shnum = (_be16(b, p + 42), _be16(b, p + 44), _be16(b, p + 46),
                                          _be16(b, p + 48))
    end = 52
    if phnum:
        end = max(end, phoff + phnum * phentsize)
    if shnum:
        end = max(end, shoff + shnum * shentsize)
    for k in range(phnum if phentsize >= 32 else 0):
        at = phoff + k * phentsize
        if at + 32 > avail:
            break
        end = max(end, _be32(b, p + at + 4) + _be32(b, p + at + 16))
    for k in range(shnum if shentsize >= 40 else 0):
        at = shoff + k * shentsize
        if at + 40 > avail:
            break
        if _be32(b, p + at + 4) != 8:   # SHT_NOBITS
            end = max(end, _be32(b, p + at + 16) + _be32(b, p + at + 20))
    return min(end, avail)


def read_program(elf):
    """The program's key, ranges and segments. ValueError when it is not an ELF this reader knows."""
    size = len(elf)
    if size < 64 or elf[:4] != MAGIC or elf[4] != 2 or elf[5] != 2:
        raise ValueError("the program isn't an ELF this reader knows")
    phoff, shoff = _be64(elf, 32), _be64(elf, 40)
    phentsize, phnum = _be16(elf, 54), _be16(elf, 56)
    shentsize, shnum = _be16(elf, 58), _be16(elf, 60)
    if phentsize < 56:
        raise ValueError("the program headers are too small")
    prog = Program()
    # RPCS3's PPUModule.cpp ppu_load_exec: each program header's type and flags; for a LOAD segment with
    # memory, its address, its memory size and its bytes (all as stored: big-endian)
    sha = hashlib.sha1()
    exec_segments = []
    for i in range(phnum):
        at = phoff + i * phentsize
        if at + 56 > size:
            raise ValueError("a program header is outside the file")
        ph = elf[at:at + 56]
        sha.update(ph[:8])
        ptype, flags = _be32(ph, 0), _be32(ph, 4)
        off, vaddr, filesz, memsz = _be64(ph, 8), _be64(ph, 16), _be64(ph, 32), _be64(ph, 40)
        if ptype != 1 or not memsz:
            continue
        if off > size or filesz > size - off or vaddr + memsz > 0x100000000:
            raise ValueError("a segment is outside the file or the address space")
        sha.update(ph[16:24])
        sha.update(ph[40:48])
        sha.update(elf[off:off + filesz])
        prog.loaded.append((vaddr, vaddr + memsz))
        prog.segments.append((vaddr, off, filesz, memsz))
        if flags & 1:
            exec_segments.append(prog.loaded[-1])
        # The SPU programs the segment carries (in the read-only data of the code segment, on the PS3)
        n = min(filesz, memsz)
        k = 0
        while k + 52 <= n:
            hit = elf.find(MAGIC, off + k, off + n)
            if hit < 0:
                break
            k = hit - off
            image = _spu_image(elf, hit, n - k)
            if image:
                prog.spu.append((vaddr + k, vaddr + k + image))
                k += image
            else:
                k += 1
    prog.key = "PPU-" + sha.hexdigest()
    # The code: the executable sections (SHF_EXECINSTR); without section headers, the executable segments whole
    if shoff and shentsize >= 40:
        for i in range(shnum):
            at = shoff + i * shentsize
            if at + 40 > size:
                break
            flags, addr, sz = _be64(elf, at + 8), _be64(elf, at + 16), _be64(elf, at + 32)
            if flags & 4 and sz and addr + sz <= 0x100000000:
                prog.code.append((addr, addr + sz))
    if not prog.code:
        prog.code = exec_segments
    return prog


# ---- the YAML reader ----------------------------------------------------------

NULL, SCALAR, MAP, SEQ = "null", "scalar", "map", "seq"


class Node:
    """kind: NULL, SCALAR (text), MAP (map: (key, Node) in the file's order) or SEQ (seq)."""

    __slots__ = ("kind", "text", "map", "seq", "line")

    def __init__(self, kind=NULL, line=0, text=""):
        self.kind = kind
        self.line = line
        self.text = text
        self.map = []
        self.seq = []

    def at(self, key):
        for k, v in self.map:
            if k == key:
                return v
        return None


class _Line:
    __slots__ = ("indent", "text", "no")

    def __init__(self, indent, text, no):
        self.indent = indent    # of the line
        self.text = text        # without the indent, the comment and trailing blanks
        self.no = no            # 1-based


def _trim(s):
    return s.lstrip(" \t").rstrip(" \t\r")


def _quote_starts(t, k, frm=0):
    """Whether a quote at t[k] starts a quoted scalar: at the start of a value, as in YAML. That is the
    text's start (`frm`), after '[' or ',' (in a flow list), after ": " or "- ", or after an anchor
    ("&name "). Elsewhere it is text, as in "Don't" or 'a 5" screen'."""
    p = k
    while p > frm and t[p - 1] in " \t":
        p -= 1
    if p == frm:
        return True
    c = t[p - 1]
    if c in "[,":
        return True
    if p == k:
        return False   # (no blank before it)
    if c == ":":
        return True
    if c == "-" and (p - 1 == frm or t[p - 2] in " \t"):
        return True
    w = p   # the word before it: an anchor or a tag
    while w > frm and t[w - 1] not in " \t":
        w -= 1
    return t[w] in "&!"


def _past_quote(t, k):
    """Past a quoted scalar's closing quote (k at its opening quote); -1 when it isn't closed in t."""
    q = t[k]
    k += 1
    while k < len(t):
        c = t[k]
        k += 1
        if c == "\\" and q == '"':
            k += 1
            continue
        if c == q:
            if q == "'" and k < len(t) and t[k] == "'":
                k += 1
                continue
            return k
    return -1


def _seq_item(t):
    return t == "-" or t.startswith("- ")


def _key_colon(t):
    """Where a "key: value" line's colon is (outside quotes and brackets, followed by a blank or the end), or -1."""
    depth = 0
    k = 0
    while k < len(t):
        c = t[k]
        if c in "\"'" and _quote_starts(t, k):
            past = _past_quote(t, k)
            if past < 0:
                return -1
            k = past - 1
        elif c in "[{":
            depth += 1
        elif c in "]}":
            depth -= 1
        elif c == ":" and depth == 0 and (k + 1 == len(t) or t[k + 1] == " "):
            return k
        k += 1
    return -1


def _unfinished(t):
    """Whether a value's text goes on in the next line: a quote or a '[' still open."""
    depth = 0
    k = 0
    while k < len(t):
        c = t[k]
        if c in "\"'" and _quote_starts(t, k):
            past = _past_quote(t, k)
            if past < 0:
                return True
            k = past - 1
        elif c == "[":
            depth += 1
        elif c == "]":
            depth -= 1
        k += 1
    return depth > 0


# the escapes in double quotes, one byte each (as yaml-cpp writes them)
_ESCAPES = {"0": "\0", "a": "\a", "b": "\b", "t": "\t", "\t": "\t", "n": "\n", "v": "\v", "f": "\f",
            "r": "\r", "e": "\x1b", " ": " ", '"': '"', "'": "'", "\\": "\\", "/": "/", "N": "\x85",
            "_": "\xa0", "L": "\xe2\x80\xa8", "P": "\xe2\x80\xa9"}
_HEX = "0123456789abcdefABCDEF"


class _Reader:
    def __init__(self, text):
        self.lines = []
        self.i = 0
        self.anchors = {}
        self._split(text)

    def read(self):
        if not self.lines:
            return Node()
        root = self._block(self.lines[0].indent)
        if self.i < len(self.lines):
            self._fail(self.lines[self.i].no, "this line's indentation doesn't fit the lines above")
        return root

    @staticmethod
    def _fail(no, why):
        raise PatchFileError(no, why)

    @staticmethod
    def _plain(t, no):
        """A plain scalar: YAML's null ("~", "null") is no value, as yaml-cpp reads it."""
        if t in ("~", "null", "Null", "NULL"):
            return Node(NULL, no)
        return Node(SCALAR, no, t)

    def _split(self, text):
        """Lines, without comments ('#' at the start or after a blank, outside quotes) and blank lines. A
        quoted scalar open at the end of a line goes on in the next (its '#' is text there too)."""
        quote = ""
        for no, raw in enumerate(text.split("\n"), 1):
            if no == 1 and raw.startswith("\xef\xbb\xbf"):
                raw = raw[3:]
            indent = len(raw) - len(raw.lstrip(" "))
            in_quote = bool(quote)
            cut = len(raw)
            k = indent
            while k < len(raw):
                c = raw[k]
                if quote:
                    if c == "\\" and quote == '"':
                        k += 1
                    elif c == quote == "'" and k + 1 < len(raw) and raw[k + 1] == "'":
                        k += 1
                    elif c == quote:
                        quote = ""
                elif c in "\"'":
                    if _quote_starts(raw, k, indent):
                        quote = c
                elif c == "#" and (k == indent or raw[k - 1] in " \t"):
                    cut = k
                    break
                k += 1
            t = _trim(raw[indent:cut])
            if not t or (not in_quote and t in ("---", "...")):
                continue
            self.lines.append(_Line(indent, t, no))

    def _quoted(self, s, p, no):
        """A quoted scalar starting at s[p] ('"' or '\\''), unescaped as yaml-cpp does; (text, past it)."""
        q = s[p]
        p += 1
        out = []
        while p < len(s):
            c = s[p]
            p += 1
            if c == q:
                if q == "'" and p < len(s) and s[p] == "'":
                    out.append("'")
                    p += 1
                    continue
                return "".join(out), p
            if c == "\\" and q == '"' and p < len(s):
                e = s[p]
                p += 1
                if e in _ESCAPES:
                    out.append(_ESCAPES[e])
                    continue
                digits = {"x": 2, "u": 4, "U": 8}.get(e)
                if not digits:
                    self._fail(no, "an unknown escape '\\%s' in a quoted text" % e)
                v = 0
                for _ in range(digits):   # a code point, written as UTF-8
                    if p >= len(s) or s[p] not in _HEX:
                        self._fail(no, "the escape '\\%s' needs %d hex digits" % (e, digits))
                    v = v * 16 + int(s[p], 16)
                    p += 1
                if 0xD800 <= v <= 0xDFFF or v > 0x10FFFF:
                    self._fail(no, "an escape names no Unicode character")
                out.append(chr(v).encode("utf-8").decode("latin-1"))
                continue
            out.append(c)
        self._fail(no, "a quote isn't closed")

    def _alias(self, t, no):
        n = self.anchors.get(t[1:])
        if n is None:
            self._fail(no, "no anchor named %s above this line" % t[1:])
        return n

    def _flow(self, s, p, no):
        """A flow sequence starting at s[p] ('['); (node, past it)."""
        n = Node(SEQ, no)
        p += 1
        while True:
            while p < len(s) and s[p] == " ":
                p += 1
            if p >= len(s):
                self._fail(no, "a '[' isn't closed")
            if s[p] == "]":
                return n, p + 1
            if s[p] == "[":
                item, p = self._flow(s, p, no)
            elif s[p] in "\"'":
                text, p = self._quoted(s, p, no)
                item = Node(SCALAR, no, text)
            else:
                q = p
                while q < len(s) and s[q] not in ",]":
                    q += 1
                t = _trim(s[p:q])
                p = q
                item = self._alias(t, no) if t and t[0] == "*" else self._plain(t, no)
            n.seq.append(item)
            while p < len(s) and s[p] == " ":
                p += 1
            if p < len(s) and s[p] == ",":
                p += 1
            elif p < len(s) and s[p] != "]":
                self._fail(no, "expected ',' or ']'")

    def _value(self, t, no, ind):
        """A value starting on a line ("[ ... ]", "*name", a quoted or a plain scalar) with the lines that go
        on with it: any lines while a '[' or a quote is open; for a plain scalar, the lines indented past
        `ind`, its parent's."""
        if t[0] == "*":
            return self._alias(t, no)
        if t[0] in "[\"'":
            while _unfinished(t) and self.i < len(self.lines):
                t += " " + self.lines[self.i].text
                self.i += 1
            if t[0] == "[":
                n, p = self._flow(t, 0, no)
            else:
                text, p = self._quoted(t, 0, no)
                n = Node(SCALAR, no, text)
            if _trim(t[min(p, len(t)):]):
                self._fail(no, "text after a ']'" if t[0] == "[" else "text after a quoted value")
            return n
        while self.i < len(self.lines) and self.lines[self.i].indent > ind:
            if _key_colon(self.lines[self.i].text) >= 0:   # (YAML: a plain text has no "key: ")
                self._fail(self.lines[self.i].no, "this line's indentation doesn't fit the lines above")
            t += " " + self.lines[self.i].text
            self.i += 1
        return self._plain(t, no)   # (a flow map "{...}" stays text: no patch field uses one)

    def _after(self, rest, ind, no, seq_parent):
        """A value after "key:" or "-": an anchor, a block scalar, more indented lines, or something on the line."""
        anchor = ""
        if rest and rest[0] == "&":
            sp = rest.find(" ")
            anchor = rest[1:] if sp < 0 else rest[1:sp]
            rest = "" if sp < 0 else _trim(rest[sp:])
        if not rest:
            nxt = self.lines[self.i] if self.i < len(self.lines) else None
            if nxt and nxt.indent > ind:
                v = self._block(nxt.indent)
            elif not seq_parent and nxt and nxt.indent == ind and _seq_item(nxt.text):
                v = self._seq(ind)   # "key:" with its "- " items at the key's own indent
            else:
                v = Node(NULL, no)
        elif rest[0] in "|>":   # a block scalar: the text is skipped
            text = ""
            while self.i < len(self.lines) and self.lines[self.i].indent > ind:
                text += self.lines[self.i].text + "\n"
                self.i += 1
            v = Node(SCALAR, no, text)
        else:
            v = self._value(rest, no, ind)
        if anchor:
            self.anchors[anchor] = v
        return v

    def _block(self, ind):
        ln = self.lines[self.i]
        if _seq_item(ln.text):
            return self._seq(ind)
        if _key_colon(ln.text) >= 0:
            return self._map(ind)
        # a scalar on lines of its own (an anchored note, a quoted text over several lines): one value, with
        # the lines at its indent or past it
        self.i += 1
        return self._value(ln.text, ln.no, ind - 1)

    def _seq(self, ind):
        n = Node(SEQ, self.lines[self.i].no)
        while self.i < len(self.lines) and self.lines[self.i].indent == ind and _seq_item(self.lines[self.i].text):
            ln = self.lines[self.i]
            rest = _trim(ln.text[1:])
            if rest and rest[0] not in "[\"'*&{|>" and _key_colon(rest) >= 0:
                # "- key: value": a map whose first entry is on the dash's line
                col = ind + (len(ln.text) - len(rest))
                ln.indent = col
                ln.text = rest
                n.seq.append(self._map(col))
                continue
            self.i += 1
            n.seq.append(self._after(rest, ind, ln.no, True))
        return n

    def _map(self, ind):
        n = Node(MAP, self.lines[self.i].no)
        while self.i < len(self.lines) and self.lines[self.i].indent == ind \
                and not _seq_item(self.lines[self.i].text):
            ln = self.lines[self.i]
            c = _key_colon(ln.text)
            if c < 0:
                self._fail(ln.no, "expected 'key: value'")
            key = _trim(ln.text[:c])
            if key and key[0] in "\"'":
                key, _ = self._quoted(key, 0, ln.no)
            self.i += 1
            n.map.append((key, self._after(_trim(ln.text[c + 1:]), ind, ln.no, False)))
        return n


def read_patch_file(text, name=""):
    """The patch file's root Node (a map). PatchFileError when it can't be read or isn't a patch file."""
    data = text.encode("utf-8", "replace").decode("latin-1")
    root = _Reader(data).read()
    if root.kind != MAP:
        raise PatchFileError(root.line, "it isn't a patch file (no 'key:' lines at the top)")
    return root


# ---- numbers, as yaml-cpp reads them for RPCS3 --------------------------------

_DIGITS = {16: re.compile("[0-9a-fA-F]+"), 8: re.compile("[0-7]+"), 10: re.compile("[0-9]+")}
_REAL = re.compile(r"[+-]?(?:[0-9]+(?:\.[0-9]*)?|\.[0-9]+)(?:[eE][+-]?[0-9]+)?")
FLT_MAX = 3.4028234663852886e+38


def number(t):
    """An integer: a sign, then 0x and hex digits, 0 and octal digits ("010" is 8), or decimal ones.
    (value, negative), or None."""
    s = _trim(t)
    negative = False
    if s and s[0] in "-+":
        negative = s[0] == "-"
        s = s[1:]
    if not s:
        return None
    base = 10
    if len(s) > 2 and s[0] == "0" and s[1] in "xX":
        base = 16
        s = s[2:]
    elif len(s) > 1 and s[0] == "0":
        base = 8
    if not _DIGITS[base].fullmatch(s):
        return None
    v = int(s, base)
    return (v, negative) if v < 1 << 64 else None


def integer(t, nbytes):
    """An integer for a field of `nbytes` bytes: any value of the unsigned type, or a negative one of
    the signed. The value as the unsigned type, or None."""
    r = number(t)
    if r is None:
        return None
    v, neg = r
    umax = (1 << (8 * nbytes)) - 1
    if not neg:
        return v if v <= umax else None
    if v > 1 << (8 * nbytes - 1):
        return None
    return (0 - v) & umax


def real(t, f32):
    """A float: decimal ("1.5", "-2", "1e-3"), or YAML's ".inf", "-.inf" and ".nan"; not hex. Too big
    for its type: None."""
    s = _trim(t)
    rest = s[1:] if s[:1] in ("-", "+") else s
    if rest in (".inf", ".Inf", ".INF"):
        return float("-inf") if s[:1] == "-" else float("inf")
    if s == rest and rest in (".nan", ".NaN", ".NAN"):
        return float("nan")
    if not _REAL.fullmatch(s):
        return None
    d = float(s)
    if d in (float("inf"), float("-inf")) or (f32 and abs(d) > FLT_MAX):
        return None
    return d


# ---- patches ------------------------------------------------------------------

class Patch:
    """One patch of a patch file, in the order it applies. `why` is the first reason it is left out
    ("" = fine), `code` that a write changes the program's code. An unreadable file is one Patch with name ""."""

    def __init__(self, file, name, writes, why="", code=False):
        self.file = file
        self.name = name
        self.writes = writes   # (address, bytes)
        self.why = why
        self.code = code

    def __repr__(self):
        return "Patch(%r, %r, %d writes, why=%r, code=%r)" % (self.file, self.name, len(self.writes),
                                                            self.why, self.code)


_CODE_CAVE = ("it uses '%s', which puts new code outside the program's code (a code cave): "
              "that is stage 5c, not built yet")
_CPP_NAMES = {"code_alloc": "calloc", "jump_link": "jumpl", "jump_func": "jumpf", "bp_exec": "bpex",
              "c_utf8": "cutf8"}
_INT_TYPES = {"byte": 1, "be16": 2, "le16": 2, "be32": 4, "le32": 4, "bd32": 4, "be64": 8, "le64": 8, "bd64": 8}


class _Builder:
    def __init__(self, config):
        self.config = config   # the patch's "Configurable Values"
        self.writes = []
        self.why = ""          # the first reason it can't be applied

    def no(self, w):
        if not self.why:
            self.why = w

    def field(self, n):
        """A number field: a configurable value's name stands for its "Value"."""
        if n is None or n.kind != SCALAR:
            return ""
        if self.config is not None and self.config.kind == MAP:
            c = self.config.at(n.text)
            if c is not None:
                v = c.at("Value")
                if v is not None and v.kind == SCALAR:
                    return v.text
        return n.text

    def entry(self, e, modifier, depth):
        """An entry. `modifier`: the offset of the load it is in (RPCS3: the innermost load's own, not added up)."""
        if e.kind != SEQ or len(e.seq) < 2 or e.seq[0].kind != SCALAR:
            self.no("an entry (line %d) isn't [ type, address, value ]" % e.line)
            return
        typ = e.seq[0].text
        line = " (line %d)" % e.line
        addr_node = e.seq[1]
        value_node = e.seq[2] if len(e.seq) > 2 else None
        if typ == "load":
            mod, neg = 0, False
            if value_node is not None:
                r = number(value_node.text) if value_node.kind == SCALAR else None
                if r is None or r[0] > 0xFFFFFFFF:
                    self.no("a load's offset" + line + " isn't a number")
                    return
                mod, neg = r
            if neg and mod:
                self.no("a load's offset" + line + " is negative, which RPCS3 reads as 0")
                return
            if addr_node.kind != SEQ:
                self.no("a load" + line + " names no anchor of entries")
                return
            if depth > 16:
                self.no("loads nest too deep")
                return
            for sub in addr_node.seq:
                self.entry(sub, mod, depth + 1)
            return
        if typ in ("alloc", "calloc", "jump", "jumpl", "jumpf"):
            self.no(_CODE_CAVE % _u(typ))
            return
        if typ == "bpex":
            self.no("it uses 'bpex', a breakpoint for RPCS3's debugger, which this version hasn't")
            return
        if typ in ("move_file", "hide_file"):
            self.no("it uses '%s': a mod puts its files in place of the game's instead" % typ)
            return
        if typ in _CPP_NAMES:
            self.no("it uses '%s', which isn't a type in RPCS3's format (RPCS3 writes '%s')"
                    % (typ, _CPP_NAMES[typ]))
            return
        nbytes = _INT_TYPES.get(typ, 0)
        is_float = typ in ("bef32", "lef32", "bef64", "lef64")
        is_text = typ in ("utf8", "cutf8")
        if not nbytes and not is_float and not is_text:
            self.no("it uses '%s', which this reader doesn't know" % _u(typ))
            return
        if value_node is None or value_node.kind != SCALAR:
            self.no("an entry" + line + " has no value")
            return
        # An address: hex with "0x", as RPCS3 wants for these types (patch_type_uses_hex_offset)
        r = number(addr_node.text) if addr_node.kind == SCALAR and addr_node.text.startswith("0x") else None
        if r is None or r[0] + modifier > 0xFFFFFFFF:
            self.no("an address" + line + " isn't one (hex, starting with 0x)")
            return
        addr = r[0] + modifier
        big = typ[0] == "b"
        if nbytes:
            x = integer(self.field(value_node), nbytes)
            if x is None:
                self.no("a value" + line + " doesn't fit " + typ)
                return
            self.writes.append((addr, x.to_bytes(nbytes, "big" if big else "little")))
        elif is_float:
            f32 = typ[3] == "3"
            d = real(self.field(value_node), f32)
            if d is None:
                self.no("a value" + line + " isn't a decimal number that fits " + typ)
                return
            self.writes.append((addr, struct.pack(("<>"[big]) + ("f" if f32 else "d"), d)))
        else:   # utf8, cutf8: the text as it is (a configurable value's name is text here, as in RPCS3)
            data = value_node.text.encode("latin-1") + (b"\0" if typ == "cutf8" else b"")
            if data:
                self.writes.append((addr, data))


def _merge(ranges):
    out = []
    for s, e in sorted(ranges):
        if out and s <= out[-1][1]:
            out[-1] = (out[-1][0], max(out[-1][1], e))
        else:
            out.append((s, e))
    return out


def _covered(merged, a, end):
    """How many bytes of [a, end) lie in the (merged) ranges."""
    return sum(max(0, min(end, e) - max(a, s)) for s, e in merged)


def _check(prog, code, writes, guard):
    """Why the writes can't be made ("" when they can). Writes into the code are fine here."""
    for addr, data in writes:
        end = addr + len(data)
        got = _covered(code, addr, end)
        if 0 < got < len(data):
            return "it writes across the end of the program's code at " + hex32(addr)
        for s, e in prog.spu:
            if addr < e and end > s:
                return ("it changes the SPU program at %s (at %s), and the SPU programs were lifted from the "
                        "original: the program would need lifting again" % (hex32(s), hex32(addr)))
        if not any(addr >= s and end <= e for s, e in prog.loaded):
            return "it writes at %s, outside the program" % hex32(addr)
        if guard:
            why = guard(addr, len(data))
            if why:
                return why
    return ""


def _key_rank(key, prog_key, title_id):
    """Which of RPCS3's keys a block is under: 0 the program's ("PPU-..."), 1 the running title's
    ("<title ID>-PPU-...", which RPCS3 applies after the first), -1 neither."""
    if key == prog_key:
        return 0
    if title_id and key == title_id + "-" + prog_key:
        return 1
    return -1


def _fits(p, title_id, app_ver):
    """How a patch's "Games" fit the running game, in RPCS3's order of priority (patch_engine::apply):
    3 its title ID and version, 2 its title ID and "All" versions, 1 "All" titles at its version, 0 "All" and
    "All". (-1, why) when none. As RPCS3 reads them: "All" is a title ID only under the title "All"."""
    games = p.at("Games")
    if games is None or games.kind != MAP:
        return -1, ("its 'Games' isn't a list of titles" if games is not None else
                    "it names no game ('Games'), and RPCS3 applies a patch only to the games it names")
    best = -1
    wants = ""
    all_misplaced = False
    for _title, game in games.map:
        if game.kind != MAP:
            continue
        all_titles = _title == "All"
        for serial, vers in game.map:
            if all_titles != (serial == "All"):
                all_misplaced = True
                continue
            if vers.kind != SEQ:
                continue
            versions = ""
            for v in vers.seq:
                if v.kind != SCALAR:
                    continue
                versions += ("," if versions else "") + v.text
                if not all_titles and serial != title_id:
                    continue
                if app_ver and v.text == app_ver:
                    best = max(best, 1 if all_titles else 3)
                elif v.text == "All":
                    best = max(best, 0 if all_titles else 2)
            if wants.count(";") < 3:
                wants += ("; " if wants else "") + serial + " " + versions
    if best >= 0:
        return best, ""
    if not wants and all_misplaced:
        return -1, ("its 'Games' has 'All' as a title ID under a title, or a title ID under 'All', "
                    "which RPCS3 doesn't read")
    this_game = title_id + " " + app_ver if title_id else "a game whose title ID isn't known"
    return -1, "it is for %s, and this is %s" % (_u(wants) if wants else "no game", this_game)


class _Pick:
    def __init__(self, file, desc, node, order, key, fit, group, why):
        self.file, self.desc, self.node, self.order = file, desc, node, order
        self.key, self.fit, self.group, self.why = key, fit, group, why


def pick(files, prog, title_id, app_ver, guard=None):
    """Every patch for this program, in the order they apply, picked as RPCS3 and the runtime pick them:
    the files in their order (so where two write the same bytes the later file's stays); within a file the
    program's key, then the title's; for each, the patches for "All" games first and those for this game
    last. A Group has one patch: the later file's, and in a file the one RPCS3 prefers (for this game rather
    than "All"), else the first. `files`: (name, text). The ones left out have `why`. A file that can't be
    read comes back as one Patch with name "" and its reason."""
    picks = []
    for f, (fname, text) in enumerate(files):
        try:
            root = read_patch_file(text, fname)
        except PatchFileError as e:
            picks.append(_Pick(f, "", None, len(picks), -1, -1, "", "not read: " + str(e)))
            continue
        for bkey, block in root.map:
            if bkey in ("Version", "Anchors"):
                continue
            key = _key_rank(bkey, prog.key, title_id)
            if key < 0 or block.kind != MAP:
                continue
            for pname, p in block.map:
                if p.kind != MAP:
                    picks.append(_Pick(f, pname, None, len(picks), key, -1, "",
                                       "it isn't a patch (no 'Patch:' list)"))
                    continue
                fit, why = _fits(p, title_id, app_ver)
                g = p.at("Group")
                picks.append(_Pick(f, pname, p, len(picks), key, fit,
                                   g.text if g is not None and g.kind == SCALAR and fit >= 0 else "", why))
    # Groups: claimed the later file first, then by key, the best fit, the file's order
    owner = {}
    for pk in sorted(picks, key=lambda x: (-x.file, x.key, -x.fit, x.order)):
        if not pk.group:
            continue
        w = owner.setdefault(pk.group, pk)
        if w is not pk:
            pk.why = "it is in the group \"%s\", which applies one patch: \"%s\"%s" % (
                _u(pk.group), _u(w.desc), " (" + files[w.file][0] + ")" if w.file != pk.file else "")
    code = _merge(prog.code)
    out = []
    # Applied: the files in order, then by key, the patches for "All" first, the file's order
    for pk in sorted(picks, key=lambda x: (x.file, x.key, x.fit, x.order)):
        fname = files[pk.file][0]
        if pk.node is None:
            out.append(Patch(fname, _u(pk.desc), [], pk.why))
            continue
        b = _Builder(pk.node.at("Configurable Values"))
        why = pk.why
        if not why:
            lst = pk.node.at("Patch")
            if lst is None or lst.kind != SEQ:
                b.no("it has no 'Patch:' list")
            else:
                for e in lst.seq:
                    b.entry(e, 0, 0)
            why = b.why
        if not why:
            why = _check(prog, code, b.writes, guard)
        is_code = any(_covered(code, a, a + len(d)) for a, d in b.writes)
        out.append(Patch(fname, _u(pk.desc), b.writes, why, is_code))
    return out


def patched_copy(elf, prog, patches):
    """The ELF file with the fine patches' writes made, in order (so a later write stays). A write must lie in
    bytes the file has: one past a segment's file bytes (its memory only) leaves its patch out, with a `why`."""
    out = bytearray(elf)
    for pt in patches:
        if pt.why:
            continue
        at = []
        for addr, data in pt.writes:
            end = addr + len(data)
            seg = next((s for s in prog.segments if addr >= s[0] and end <= s[0] + s[3]), None)
            if seg is None:
                pt.why = "it writes at %s, outside the program" % hex32(addr)
                break
            if end > seg[0] + seg[2]:
                pt.why = ("it writes at %s, in memory the program's file has no bytes for (the end of a "
                          "segment, which the game fills at start)" % hex32(addr))
                break
            at.append(seg[1] + addr - seg[0])
        if not pt.why:
            for off, (_, data) in zip(at, pt.writes):
                out[off:off + len(data)] = data
    return bytes(out)
