#!/usr/bin/env python3
"""End-to-end checks for the MOBI/PDF -> EPUB converters in lib/BookConvert.

Generates small MOBI and PDF samples, converts them with BookConversionHarness (built with
AddressSanitizer + UBSan), and checks the EPUBs with Python's zipfile and XML parsers and with
the firmware's own ZIP reader. Malformed and mutated inputs must be refused without a crash.

Every conversion runs under a device-like heap: an unchecked allocation past it aborts the
harness, as it would abort the firmware (no C++ exceptions on the device). MOBI conversions get
MOBI_HEAP_BUDGET, the bound the streaming converter keeps whatever the length of the book; PDF
conversions get HEAP_BUDGET.

Usage: test_book_conversion.py PATH_TO_BookConversionHarness

With BOOKCONV_REFERENCE_HARNESS set to a harness built from an older revision, every conversion
the suite runs without fault options is also run through that harness, under REFERENCE_BUDGET,
and the two results must agree: where the reference converts, the EPUBs must be byte-identical.
"""
import hashlib
import html
import html.parser
import os
import random
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import time
import unittest
import xml.etree.ElementTree as ET
import zipfile
import zlib

HARNESS = None
# PSRAM a conversion may use on an 8 MB board, give or take what the reader holds already.
HEAP_BUDGET = 8 * 1024 * 1024
# What a MOBI conversion may use, for any book (docs/file-formats.md, "Conversion memory").
MOBI_HEAP_BUDGET = 2 * 1024 * 1024
# Card I/O between two progress reports of a MOBI conversion: 256 KB read (PROGRESS_IO_BYTES),
# what those reads write, and one chapter.
MOBI_IO_GAP = 768 * 1024
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0:exitcode=86",
           UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1:exitcode=87", BOOKCONV_HEAP_BUDGET=str(HEAP_BUDGET))


def run(*args, timeout=120, budget=HEAP_BUDGET):
    env = dict(ENV, BOOKCONV_HEAP_BUDGET=str(budget))
    proc = subprocess.run([HARNESS, *map(str, args)], capture_output=True, timeout=timeout, env=env)
    if proc.returncode != 0:
        raise AssertionError(f"harness {args[0]} exited {proc.returncode}\n{proc.stderr.decode(errors='replace')[-4000:]}")
    return proc.stdout


# The reference harness keeps a whole MOBI text in memory: give it room for the largest.
REFERENCE_BUDGET = 64 * 1024 * 1024
REFERENCE = os.environ.get("BOOKCONV_REFERENCE_HARNESS")
DIFFERENTIAL = {}  # outcome and format -> count


def differential(src, result, epub, budget):
    """Converts src with the reference harness and checks it agrees with `result`."""
    def count(outcome):
        key = outcome + (" pdf" if src.lower().endswith(".pdf") else " mobi")
        DIFFERENTIAL[key] = DIFFERENTIAL.get(key, 0) + 1

    ref_cache = tempfile.mkdtemp(prefix="ref_")
    try:
        ref_epub = os.path.join(ref_cache, "c", "converted.epub")
        env = dict(ENV, BOOKCONV_HEAP_BUDGET=str(REFERENCE_BUDGET))
        proc = subprocess.run([REFERENCE, "convert", src, os.path.dirname(ref_epub), ref_epub], capture_output=True,
                              timeout=900, env=env)
        if proc.returncode != 0:
            raise AssertionError(f"reference harness exited {proc.returncode}: {proc.stderr.decode()[-2000:]}")
        ref = dict(kv.split("=") for kv in proc.stdout.decode().split())["result"]
        if result == "NoMemory" and ref != "NoMemory" and budget < REFERENCE_BUDGET:  # ran short by design
            count("skipped_no_memory")
            return
        if ref != "Ok" or result != "Ok":
            assert ref == result, f"{os.path.basename(src)}: reference {ref}, now {result}"
            count("both_failed")
            return
        assert read_bytes(ref_epub) == read_bytes(epub), f"{os.path.basename(src)}: EPUB differs from the reference"
        count("identical")
    finally:
        shutil.rmtree(ref_cache, ignore_errors=True)


def default_budget(src):
    return HEAP_BUDGET if src.lower().endswith(".pdf") else MOBI_HEAP_BUDGET


def convert(src, cache, *options, budget=None, timeout=120):
    """Options as the harness takes them: cancel=N, diskfull=N, failread=N, failwrite=N, failalloc=N, failopen=T,
    failrename=T."""
    budget = budget or default_budget(src)
    epub = os.path.join(cache, "converted.epub")
    out = run("convert", src, cache, epub, *options, budget=budget, timeout=timeout).decode()
    fields = dict(kv.split("=") for kv in out.split())
    if not src.lower().endswith(".pdf") and not options:
        assert int(fields["max_io_gap"]) <= MOBI_IO_GAP, f"{os.path.basename(src)}: {fields['max_io_gap']} bytes of I/O between reports"
    if REFERENCE and not options:
        differential(src, fields["result"], epub, budget)
    return fields


def read_bytes(path):
    with open(path, "rb") as f:
        return f.read()


# ---------------------------------------------------------------- PalmDOC / MOBI writer


def palmdoc_compress(data: bytes) -> bytes:
    out = bytearray()
    i = 0
    n = len(data)
    while i < n:
        best_len, best_dist = 0, 0
        lo = max(0, i - 2047)
        for length in range(min(10, n - i), 2, -1):
            pos = data.rfind(data[i:i + length], lo, i + length - 1)
            if 0 <= pos < i and i - pos <= 2047:
                best_len, best_dist = length, i - pos
                break
        if best_len >= 3:
            pair = 0x8000 | (best_dist << 3) | (best_len - 3)
            out += struct.pack(">H", pair)
            i += best_len
            continue
        c = data[i]
        if c == 0x20 and i + 1 < n and 0x40 <= data[i + 1] <= 0x7F:
            out.append(data[i + 1] ^ 0x80)
            i += 2
        elif c == 0 or 0x09 <= c <= 0x7F:
            out.append(c)
            i += 1
        else:
            run_ = bytearray()
            while i < n and len(run_) < 8 and not (data[i] == 0 or 0x09 <= data[i] <= 0x7F):
                run_.append(data[i])
                i += 1
            out.append(len(run_))
            out += run_
    return bytes(out)


def trailing_entry(payload: bytes) -> bytes:
    """A TBS-style trailing entry: payload, then its total size as a backward varint."""
    size = len(payload) + 1
    if size >= 0x80:
        size += 1
        return payload + bytes([0x80 | (size >> 7), size & 0x7F])
    return payload + bytes([0x80 | size])


def utf8_overlap(chunk: bytes, following: bytes) -> bytes:
    """The bytes of `following` that complete a UTF-8 sequence cut at the end of `chunk`."""
    for back in range(1, 4):
        if back > len(chunk):
            break
        lead = chunk[-back]
        if lead & 0xC0 == 0x80:
            continue
        need = 2 if lead >= 0xC0 else 1
        need = 3 if lead >= 0xE0 else need
        need = 4 if lead >= 0xF0 else need
        return following[:max(0, need - back)] if lead >= 0xC0 else b""
    return b""


def build_mobi(text: bytes, *, title="Sample Book", author="Jane Writer", encoding=1252, compression=2,
               images=(), cover_index=None, encryption=0, version=6, text_length=None,
               zero_length_records=False, record_size=4096, extra_flags=1, huff=None):
    """extra_flags: bit 0 adds a multibyte trailer (with the overlap bytes of a UTF-8 sequence cut at
    the record end), each higher bit a TBS-style trailing entry. huff: a HuffCodec for compression 17480."""
    chunks = [text[i:i + record_size] for i in range(0, len(text), record_size)] or [b""]
    rng = random.Random(len(text))
    records = []
    compressed = {}  # large generated books repeat their records
    for ci, chunk in enumerate(chunks):
        if compression == 2:
            body = compressed.get(chunk) or compressed.setdefault(chunk, palmdoc_compress(chunk))
        elif compression == 17480:
            body = compressed.get(chunk) or compressed.setdefault(chunk, huff.encode(chunk))
        else:
            body = chunk
        trailer = b""
        if extra_flags & 1:
            overlap = utf8_overlap(chunk, chunks[ci + 1]) if encoding == 65001 and ci + 1 < len(chunks) else b""
            trailer += overlap + bytes([len(overlap) | 0x04])  # high bits are not part of the count
        for bit in range(15, 0, -1):  # the lowest flag's entry comes last
            if extra_flags >> bit & 1:
                trailer += trailing_entry(bytes(rng.randrange(256) for _ in range(rng.randrange(1, 150))))
        records.append(body + trailer)
    text_records = len(records)
    if zero_length_records:
        records.append(b"")  # zero-length padding between text and images
    first_image = len(records) + 1
    records += list(images)
    if zero_length_records:
        records.append(b"")
    huff_record = 0
    if compression == 17480:
        huff_record = len(records) + 1
        records += [huff.huff_record()] + huff.cdic_records()
    records.append(b"\xe9\x8e\x0d\x0a")  # EOF record

    exth_entries = [(100, author.encode("utf-8" if encoding == 65001 else "cp1252")),
                    (503, title.encode("utf-8" if encoding == 65001 else "cp1252"))]
    if cover_index is not None:
        exth_entries.append((201, struct.pack(">I", cover_index)))
    exth_body = b"".join(struct.pack(">II", t, len(d) + 8) + d for t, d in exth_entries)
    exth = b"EXTH" + struct.pack(">II", 12 + len(exth_body), len(exth_entries)) + exth_body
    exth += b"\x00" * (-len(exth) % 4)

    mobi_len = 232
    header = bytearray(16 + mobi_len)
    struct.pack_into(">HHIHHHH", header, 0, compression, 0, len(text) if text_length is None else text_length,
                     text_records, record_size, encryption, 0)
    header[16:20] = b"MOBI"
    struct.pack_into(">I", header, 20, mobi_len)
    struct.pack_into(">I", header, 24, 2)  # book
    struct.pack_into(">I", header, 28, encoding)
    struct.pack_into(">I", header, 36, version)
    full_name = title.encode("utf-8" if encoding == 65001 else "cp1252")
    struct.pack_into(">II", header, 84, len(header) + len(exth), len(full_name))
    struct.pack_into(">I", header, 108, first_image if images else 0xFFFFFFFF)
    struct.pack_into(">II", header, 112, huff_record, 1 + len(huff.cdic_records()) if huff_record else 0)
    struct.pack_into(">I", header, 128, 0x40)
    struct.pack_into(">HH", header, 208, 1, len(records))
    struct.pack_into(">H", header, 242, extra_flags)
    record0 = bytes(header) + exth + full_name + b"\x00\x00"

    all_records = [record0] + records
    pdb = bytearray(78)
    pdb[0:len(b"sample")] = b"sample"
    pdb[60:68] = b"BOOKMOBI"
    struct.pack_into(">H", pdb, 76, len(all_records))
    offset = 78 + 8 * len(all_records) + 2
    table = bytearray()
    for idx, rec in enumerate(all_records):
        table += struct.pack(">II", offset, idx * 2)
        offset += len(rec)
    return bytes(pdb) + bytes(table) + b"\x00\x00" + b"".join(all_records)


class HuffCodec:
    """HUFF/CDIC compression as Kindlegen writes it (MobileRead wiki "HUFF/CDIC"): canonical codes
    of 8, 10 and 12 bits over a phrase dictionary split into CDIC records of 2^code_bits phrases.
    Every byte value is a one-byte terminal phrase; words get phrases of their own, and `nested`
    phrases are stored compressed (flag bit clear), so decoding them recurses. The 12-bit codes take
    the lowest phrase indices, so maxcode + 1 exceeds 2^codelen for the 8 and 10-bit codes: the
    32-bit wraparound that real dictionaries rely on."""

    COMMON = b" etaoinshrdlucmfwypvbgkjqxz.,"

    def __init__(self, words, nested=(), code_bits=6):
        self.code_bits = code_bits
        nested = [n.encode() if isinstance(n, str) else n for n in nested]
        short = [w.encode() if isinstance(w, str) else w for w in words][:40]
        short += [bytes([c]) for c in self.COMMON if bytes([c]) not in short][:40 - len(short)]
        literals = [bytes([b]) for b in range(256) if bytes([b]) not in short]
        middle = [l for l in literals if 0x20 <= l[0] < 0x7F]
        rest = [l for l in literals if not 0x20 <= l[0] < 0x7F]
        # (bytes, terminal, length), in phrase-index order: 12-bit, then 8-bit, then 10-bit codes.
        entries = [(l, True, 12) for l in rest] + [(w, True, 8) for w in short] + \
            [(l, True, 10) for l in middle] + [(b"", False, 10) for _ in nested]
        self.phrases = [(d, t) for d, t, _ in entries]
        self.lengths = [l for _, _, l in entries]
        self.codes, self.mincode, self.maxc = {}, {}, {}
        nxt = 1 << 32  # codes are handed out downwards, shortest first
        for length in range(1, 33):
            rs = [r for r, l in enumerate(self.lengths) if l == length]
            if not rs:
                self.mincode[length] = nxt >> (32 - length)
                self.maxc[length] = 0
                continue
            c_hi = (nxt >> (32 - length)) - 1
            c_lo = c_hi - len(rs) + 1
            # r = maxc - c: codes descend while r ascends; r must stay below 2^length.
            assert c_lo >= 0 and rs == list(range(rs[0], rs[0] + len(rs))) and rs[-1] < (1 << length)
            self.maxc[length] = c_hi + rs[0]
            for k, r in enumerate(rs):
                self.codes[r] = (c_hi - k, length)
            self.mincode[length] = c_lo
            nxt = c_lo << (32 - length)
        assert any(self.maxc[l] + 1 > (1 << l) for l in (8, 10)), "no wraparound exercised"
        self.nested = []
        for k, text in enumerate(nested):
            r = len(entries) - len(nested) + k
            self.phrases[r] = (self._bits(self._tokens(text)), False)
            self.nested.append((self._tokens(text), r))

    def _tokens(self, data: bytes):
        """Greedy longest match against the terminal phrases."""
        terminal = {p: r for r, (p, t) in enumerate(self.phrases) if t}
        longest = max(len(p) for p in terminal)
        out, i = [], 0
        while i < len(data):
            for n in range(min(longest, len(data) - i), 0, -1):
                r = terminal.get(data[i:i + n])
                if r is not None:
                    out.append(r)
                    i += n
                    break
        return out

    def _bits(self, tokens) -> bytes:
        acc, nbits = 0, 0
        for r in tokens:
            code, length = self.codes[r]
            acc = (acc << length) | code
            nbits += length
        pad = -nbits % 8
        return (acc << pad).to_bytes((nbits + pad) // 8, "big")

    def encode(self, data: bytes) -> bytes:
        tokens = self._tokens(data)
        # Each nested phrase stands in wherever its text appears, so decoding recurses.
        for sub, r in self.nested:
            j, out = 0, []
            while j < len(tokens):
                if tokens[j:j + len(sub)] == sub:
                    out.append(r)
                    j += len(sub)
                else:
                    out.append(tokens[j])
                    j += 1
            tokens = out
        return self._bits(tokens)

    def huff_record(self) -> bytes:
        table1 = []
        for b in range(256):
            entry = 9  # prefix of a longer code: the decoder searches from 9 bits
            for length in range(1, 9):
                if not self.maxc[length]:
                    continue
                c_hi = max(c for c, l in self.codes.values() if l == length)
                if self.mincode[length] << (32 - length) <= b << 24 < (c_hi + 1) << (32 - length):
                    entry = (self.maxc[length] << 8) | 0x80 | length
            table1.append(entry)
        dict2 = []
        for length in range(1, 33):
            dict2 += [self.mincode[length] & 0xFFFFFFFF, self.maxc[length]]
        return (b"HUFF" + struct.pack(">IIIII", 24, 24, 24 + 1024, 0, 0) + struct.pack(">256I", *table1) +
                struct.pack(">64I", *dict2))

    def cdic_records(self):
        per = 1 << self.code_bits
        records = []
        for start in range(0, len(self.phrases), per):
            group = self.phrases[start:start + per]
            index, body = bytearray(), bytearray()
            for data, terminal in group:
                index += struct.pack(">H", 2 * len(group) + len(body))
                body += struct.pack(">H", len(data) | (0x8000 if terminal else 0)) + data
            records.append(b"CDIC" + struct.pack(">III", 16, len(self.phrases), self.code_bits) + bytes(index + body))
        return records


def pdb_book(records):
    """A PDB container around raw records, the first being record 0."""
    hdr = bytearray(78)
    hdr[0:8] = b"hostile\0"
    hdr[60:68] = b"BOOKMOBI"
    struct.pack_into(">H", hdr, 76, len(records))
    off = 78 + 8 * len(records) + 2
    table = bytearray()
    for i, r in enumerate(records):
        table += struct.pack(">II", off, i * 2)
        off += len(r)
    return bytes(hdr) + bytes(table) + b"\0\0" + b"".join(records)


def raw_record0(compression, text_len, text_records, first_image=0, huff_rec=0, huff_count=0, encoding=65001,
                exth=b""):
    """MOBI record 0 without trailing-entry flags, optionally with an EXTH block."""
    r = bytearray(256)
    struct.pack_into(">HHIHHHH", r, 0, compression, 0, text_len, text_records, 4096, 0, 0)
    r[16:20] = b"MOBI"
    struct.pack_into(">I", r, 20, 240)
    struct.pack_into(">I", r, 28, encoding)
    struct.pack_into(">I", r, 36, 6)
    struct.pack_into(">III", r, 108, first_image, huff_rec, huff_count)
    struct.pack_into(">I", r, 128, 0x40 if exth else 0)
    return bytes(r) + exth


def text_book(body: bytes, images=(), **kw):
    """Uncompressed raw-record book: body in 64 KB records, then image records."""
    recs = [body[i:i + 65536] for i in range(0, len(body), 65536)]
    first = 1 + len(recs) if images else 0
    return pdb_book([raw_record0(1, len(body), len(recs), first_image=first, **kw)] + recs + list(images))


# ---------------------------------------------------------------- GIF writer


def lzw_encode(indices, min_code_size):
    clear, eoi = 1 << min_code_size, (1 << min_code_size) + 1
    code_size = min_code_size + 1
    table = {bytes([i]): i for i in range(clear)}
    next_code = eoi + 1
    bits, nbits, out = 0, 0, bytearray()

    def emit(code):
        nonlocal bits, nbits
        bits |= code << nbits
        nbits += code_size
        while nbits >= 8:
            out.append(bits & 0xFF)
            bits >>= 8
            nbits -= 8

    emit(clear)
    w = b""
    for k in indices:
        wk = w + bytes([k])
        if wk in table:
            w = wk
            continue
        emit(table[w])
        if next_code < 4096:
            table[wk] = next_code
            next_code += 1
            if next_code > (1 << code_size) and code_size < 12:
                code_size += 1
        else:
            emit(clear)
            table = {bytes([i]): i for i in range(clear)}
            next_code, code_size = eoi + 1, min_code_size + 1
        w = bytes([k])
    if w:
        emit(table[w])
    emit(eoi)
    if nbits:
        out.append(bits & 0xFF)
    return bytes(out)


def build_gif(width, height, palette, indices, transparent=None):
    gct_bits = max(1, (len(palette) - 1).bit_length())
    pal = b"".join(bytes(rgb) for rgb in palette) + b"\x00\x00\x00" * ((1 << gct_bits) - len(palette))
    out = b"GIF89a" + struct.pack("<HHBBB", width, height, 0x80 | (gct_bits - 1), 0, 0) + pal
    if transparent is not None:
        out += b"\x21\xf9\x04\x01\x00\x00" + bytes([transparent]) + b"\x00"
    out += b"\x2c" + struct.pack("<HHHHB", 0, 0, width, height, 0)
    min_code = max(2, gct_bits)
    data = lzw_encode(indices, min_code)
    out += bytes([min_code])
    for i in range(0, len(data), 255):
        block = data[i:i + 255]
        out += bytes([len(block)]) + block
    return out + b"\x00\x3b"


def parse_png(data):
    assert data[:8] == b"\x89PNG\r\n\x1a\n", "PNG signature"
    pos, chunks = 8, {}
    idat = b""
    while pos < len(data):
        length, kind = struct.unpack(">I4s", data[pos:pos + 8])
        body = data[pos + 8:pos + 8 + length]
        crc = struct.unpack(">I", data[pos + 8 + length:pos + 12 + length])[0]
        assert zlib.crc32(kind + body) & 0xFFFFFFFF == crc, f"CRC of {kind}"
        if kind == b"IDAT":
            idat += body
        else:
            chunks[kind] = body
        pos += 12 + length
    width, height, depth, color = struct.unpack(">IIBB", chunks[b"IHDR"][:10])
    raw = zlib.decompress(idat)
    bpp = {3: 1, 0: 1, 2: 3}[color]
    stride = width * bpp + 1
    assert len(raw) == stride * height, "IDAT size"
    rows = [raw[r * stride + 1:(r + 1) * stride] for r in range(height)]
    assert all(raw[r * stride] == 0 for r in range(height)), "filter type 0"
    return width, height, color, chunks, b"".join(rows)


# ---------------------------------------------------------------- PDF writer


def pdf_string(s: str) -> bytes:
    out = bytearray(b"(")
    for b in s.encode("cp1252"):
        if b in b"()\\":
            out += b"\\" + bytes([b])
        elif b >= 0x80:
            out += b"\\%03o" % b
        else:
            out.append(b)
    return bytes(out + b")")


def build_pdf(pages, *, title=None, author=None, encrypt=False, images=None, xref_stream=False, compress=True):
    """pages: list of lists of text lines. images: {page_index: [(name, dict_bytes, data)]}."""
    objs = {}
    font_num = 3
    objs[font_num] = b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>"
    next_num = 4
    page_nums = []
    for pi, lines in enumerate(pages):
        content = bytearray(b"BT /F1 12 Tf 72 720 Td 14 TL\n")
        for li, line in enumerate(lines):
            if line == "":
                content += b"0 -14 Td\n"
                continue
            content += pdf_string(line) + b" Tj T*\n"
        content += b"ET\n"
        xobjs = b""
        for name, dict_bytes, data in (images or {}).get(pi, []):
            img_num = next_num
            next_num += 1
            objs[img_num] = (dict_bytes + b" /Length %d >>\nstream\n" % len(data) + data + b"\nendstream")
            xobjs += b"/%s %d 0 R " % (name.encode(), img_num)
            content += b"q 100 0 0 100 72 300 cm /%s Do Q\n" % name.encode()
        data = zlib.compress(bytes(content)) if compress else bytes(content)
        filt = b" /Filter /FlateDecode" if compress else b""
        content_num = next_num
        objs[content_num] = b"<< /Length %d%s >>\nstream\n" % (len(data), filt) + data + b"\nendstream"
        page_num = next_num + 1
        next_num += 2
        res = b"<< /Font << /F1 3 0 R >>" + (b" /XObject << " + xobjs + b">>" if xobjs else b"") + b" >>"
        objs[page_num] = b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources " + res + \
            b" /Contents %d 0 R >>" % content_num
        page_nums.append(page_num)
    objs[1] = b"<< /Type /Catalog /Pages 2 0 R >>"
    objs[2] = b"<< /Type /Pages /Kids [" + b" ".join(b"%d 0 R" % n for n in page_nums) + \
        b"] /Count %d >>" % len(page_nums)
    info_num = None
    if title is not None or author is not None:
        info_num = next_num
        next_num += 1
        parts = []
        if title is not None:
            parts.append(b"/Title <FEFF" + title.encode("utf-16-be").hex().upper().encode() + b">")
        if author is not None:
            parts.append(b"/Author " + pdf_string(author))
        objs[info_num] = b"<< " + b" ".join(parts) + b" >>"
    enc_num = None
    if encrypt:
        enc_num = next_num
        next_num += 1
        objs[enc_num] = b"<< /Filter /Standard /V 1 /R 2 /O <00> /U <00> /P -4 >>"

    out = bytearray(b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n")
    offsets = {}
    for num in sorted(objs):
        offsets[num] = len(out)
        out += b"%d 0 obj\n" % num + objs[num] + b"\nendobj\n"
    size = next_num
    trailer_extra = b" /Root 1 0 R" + (b" /Info %d 0 R" % info_num if info_num else b"") + \
        (b" /Encrypt %d 0 R" % enc_num if enc_num else b"")
    if xref_stream:
        xref_num = size
        offsets[xref_num] = len(out)
        rows = bytearray()
        for num in range(xref_num + 1):
            if num in offsets:
                rows += struct.pack(">BIH", 1, offsets[num], 0)
            else:
                rows += struct.pack(">BIH", 0, 0, 0xFFFF)
        data = zlib.compress(bytes(rows))
        xref_at = len(out)
        out += b"%d 0 obj\n<< /Type /XRef /Size %d /W [1 4 2] /Filter /FlateDecode /Length %d%s >>\nstream\n" % (
            xref_num, xref_num + 1, len(data), trailer_extra) + data + b"\nendstream\nendobj\n"
    else:
        xref_at = len(out)
        out += b"xref\n0 %d\n0000000000 65535 f \n" % size
        for num in range(1, size):
            out += b"%010d 00000 n \n" % offsets[num] if num in offsets else b"0000000000 65535 f \n"
        out += b"trailer\n<< /Size %d%s >>\n" % (size, trailer_extra)
    out += b"startxref\n%d\n%%%%EOF\n" % xref_at
    return bytes(out)


def assemble_pdf(objs):
    """Classic-xref PDF from {object number: body}; the catalog is object 1."""
    out = bytearray(b"%PDF-1.4\n")
    offsets = {}
    for num in sorted(objs):
        offsets[num] = len(out)
        out += b"%d 0 obj\n" % num + objs[num] + b"\nendobj\n"
    size = max(objs) + 1
    xref_at = len(out)
    out += b"xref\n0 %d\n0000000000 65535 f \n" % size
    for num in range(1, size):
        out += b"%010d 00000 n \n" % offsets[num] if num in offsets else b"0000000000 65535 f \n"
    out += b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (size, xref_at)
    return bytes(out)


def write_pdf(objs, *, xref="classic", objstm=(), trailer=b"/Root 1 0 R", base=None):
    """PDF from {object number: body}. xref: "classic", "stream" (W [1 4 2]) or "predictor" (the
    same stream with PNG Up-filtered rows, /Predictor 12). Objects in `objstm` are stored in one
    compressed object stream, which needs an xref stream. With `base` (an earlier file), the objects
    are appended as an incremental update whose trailer points back at the old xref with /Prev."""
    out = bytearray(base if base else b"%PDF-1.5\n%\xe2\xe3\xcf\xd3\n")
    if base:
        trailer += b" /Prev %d" % int(re.findall(rb"startxref\s+(\d+)", base)[-1])
        base_size = int(re.findall(rb"/Size (\d+)", base)[-1])
    entries = {}  # num -> (type, field2, field3)
    for num in sorted(n for n in objs if n not in objstm):
        entries[num] = (1, len(out), 0)
        out += b"%d 0 obj\n" % num + objs[num] + b"\nendobj\n"
    top = max(objs)
    if objstm:
        assert xref != "classic"
        top += 1
        header, body = bytearray(), bytearray()
        for i, num in enumerate(sorted(objstm)):
            header += b"%d %d " % (num, len(body))
            body += objs[num] + b"\n"
            entries[num] = (2, top, i)
        data = zlib.compress(bytes(header) + bytes(body))
        entries[top] = (1, len(out), 0)
        out += (b"%d 0 obj\n<< /Type /ObjStm /N %d /First %d /Length %d /Filter /FlateDecode >>\nstream\n" %
                (top, len(objstm), len(header), len(data)) + data + b"\nendstream\nendobj\n")
    size = max(top + 1, base_size if base else 0)
    if xref == "classic":
        xref_at = len(out)
        out += b"xref\n0 1\n0000000000 65535 f \n"
        for num in sorted(entries):
            out += b"%d 1\n%010d 00000 n \n" % (num, entries[num][1])
        out += b"trailer\n<< /Size %d %s >>\n" % (size, trailer)
    else:
        xref_num = size
        size += 1
        entries[xref_num] = (1, len(out), 0)
        rows = [struct.pack(">BIH", *entries.get(num, (0, 0, 0xFFFF))) for num in range(size)]
        parms = b""
        if xref == "predictor":
            prev, filtered = bytes(7), bytearray()
            for row in rows:
                filtered += b"\x02" + bytes((a - b) & 0xFF for a, b in zip(row, prev))
                prev = row
            data = zlib.compress(bytes(filtered))
            parms = b" /DecodeParms << /Predictor 12 /Columns 7 >>"
        else:
            data = zlib.compress(b"".join(rows))
        xref_at = len(out)
        out += (b"%d 0 obj\n<< /Type /XRef /Size %d /W [1 4 2] /Filter /FlateDecode%s /Length %d %s >>\nstream\n" %
                (xref_num, size, parms, len(data), trailer) + data + b"\nendstream\nendobj\n")
    out += b"startxref\n%d\n%%%%EOF\n" % xref_at
    return bytes(out)


def pdf_stream(body, extra=b""):
    return b"<< /Length %d%s >>\nstream\n" % (len(body), extra) + body + b"\nendstream"


def one_page_pdf(content, *, font=b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>", extra=None,
                 resources=b"", compress=True):
    """Catalog 1, pages 2, page 3, contents 4, font 5 (as /F1), then `extra` objects from 6."""
    data = zlib.compress(content) if compress else content
    objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
            3: b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Resources << /Font << /F1 5 0 R >> " +
            resources + b" >> /Contents 4 0 R >>",
            4: pdf_stream(data, b" /Filter /FlateDecode" if compress else b""), 5: font}
    for i, body in enumerate(extra or [], 6):
        objs[i] = body
    return write_pdf(objs)


# ---------------------------------------------------------------- EPUB checks


class TextCollector(html.parser.HTMLParser):
    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.parts = []

    def handle_data(self, data):
        self.parts.append(data)


def check_fuzz_outputs(testcase, work):
    """Every EPUB a mutated input converted into must still be a valid EPUB of well-formed XHTML."""
    kept = sorted(n for n in os.listdir(work) if n.startswith("ok_"))
    testcase.assertTrue(kept, "fuzzing kept no successful conversions")
    for name in kept:
        with testcase.subTest(name):
            check_epub(testcase, os.path.join(work, name))


def words_of_html(markup: str):
    c = TextCollector()
    c.feed(markup)
    return " ".join(c.parts).split()


XHTML = "{http://www.w3.org/1999/xhtml}"
OPF = "{http://www.idpf.org/2007/opf}"
DC = "{http://purl.org/dc/elements/1.1/}"


def check_epub(testcase, path):
    """Validates the EPUB structure and returns (metadata, spine texts, zipfile names)."""
    testcase.assertTrue(zipfile.is_zipfile(path), "not a zip")
    with zipfile.ZipFile(path) as z:
        testcase.assertIsNone(z.testzip(), "CRC mismatch")
        infos = z.infolist()
        testcase.assertEqual(infos[0].filename, "mimetype")
        testcase.assertEqual(infos[0].compress_type, zipfile.ZIP_STORED)
        testcase.assertEqual(z.read("mimetype"), b"application/epub+zip")
        container = ET.fromstring(z.read("META-INF/container.xml"))
        rootfile = container.find(".//{urn:oasis:names:tc:opendocument:xmlns:container}rootfile").get("full-path")
        opf = ET.fromstring(z.read(rootfile))
        base = rootfile.rsplit("/", 1)[0] + "/"
        manifest = {item.get("id"): item for item in opf.find(f"{OPF}manifest")}
        for item in manifest.values():
            testcase.assertIn(base + item.get("href"), z.namelist(), item.get("href"))
        spine = opf.find(f"{OPF}spine")
        testcase.assertEqual(spine.get("toc"), "ncx")
        ET.fromstring(z.read(base + manifest["ncx"].get("href")))
        itemrefs = [ref.get("idref") for ref in spine]
        testcase.assertTrue(itemrefs, "empty spine")
        texts = []
        for idref in itemrefs:
            testcase.assertIn(idref, manifest)
            doc = ET.fromstring(z.read(base + manifest[idref].get("href")))  # well-formed XML
            body = doc.find(f"{XHTML}body")
            texts.append(" ".join(" ".join(body.itertext()).split()))
            for img in doc.iter(f"{XHTML}img"):
                testcase.assertIn(base + img.get("src"), z.namelist(), "dangling <img>")
        meta = opf.find(f"{OPF}metadata")
        metadata = {"title": meta.findtext(f"{DC}title"), "creator": meta.findtext(f"{DC}creator"),
                    "identifier": meta.findtext(f"{DC}identifier")}
        cover = [m.get("content") for m in meta.iter(f"{OPF}meta") if m.get("name") == "cover"]
        metadata["cover"] = manifest[cover[0]].get("href") if cover else None
        # The firmware's own ZIP reader must read the same bytes, the streamed entries (package
        # files, MOBI images) included.
        streamed = [rootfile, base + manifest["ncx"].get("href")]
        streamed += [n for n in z.namelist() if n.startswith(base + "images/")][:3]
        for name in streamed:
            testcase.assertEqual(run("readzip", path, name), z.read(name), name)
        return metadata, texts, z.namelist(), {n: z.read(n) for n in z.namelist() if n.startswith(base + "images/")}


SAMPLE_HTML = (
    "<html><head><guide><reference type=\"toc\" filepos=0000001234/></guide></head><body>"
    "<h1>Chapter One</h1><p>It was a bright cold day in April, and the clocks were striking thirteen.</p>"
    "<p align=\"center\">Fish &amp; chips &lt;cheap&gt; caf\xe9 \u201cquoted\u201d &eacute;t&eacute; &#8212; &#x263A; done.</p>"
    "<p>An image follows.</p><img recindex=\"00001\"><p>After the picture, <b>bold</b> and <i>italic "
    "<font size=\"2\">small</font></i> text.<br>Line two.</p>"
    "<mbp:pagebreak/><h2>Chapter Two</h2><p>Second chapter text repeats repeats repeats repeats repeats "
    "repeats repeats for compression.</p><blockquote><p>Quoted block.</blockquote>"
    "<hr / ><p class=\"x\" / >Stray slashes <a href=x / y>link text</a> survive.</p><div =junk>Junk attr.</div>"
    "<!-- a comment <p>hidden</p> --><p>Last words.</p></body></html>"
)
GIF_PALETTE = [(0, 0, 0), (255, 0, 0), (0, 255, 0), (10, 20, 30)]
GIF_INDICES = [(x + y) % 4 for y in range(6) for x in range(5)]


def expected_words(markup_bytes: bytes, encoding: str):
    markup = markup_bytes.decode(encoding, errors="replace")
    markup = re.sub(r"<!--.*?-->", "", markup, flags=re.S)
    return words_of_html(markup)


class MobiTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, data):
        path = os.path.join(self.dir, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def sample(self, **kw):
        gif = build_gif(5, 6, GIF_PALETTE, GIF_INDICES, transparent=3)
        jpeg = b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00\xff\xd9"
        return build_mobi(SAMPLE_HTML.encode("cp1252"), images=[gif, jpeg], cover_index=1, **kw)

    def test_cp1252_book_converts_with_text_metadata_images(self):
        src = self.write("book.mobi", self.sample())
        cache = os.path.join(self.dir, "cache")
        result = convert(src, cache)
        self.assertEqual(result["result"], "Ok")
        self.assertEqual(result["monotonic"], "1")
        self.assertEqual(result["last"], "100")
        meta, texts, names, images = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertEqual(meta["title"], "Sample Book")
        self.assertEqual(meta["creator"], "Jane Writer")
        self.assertTrue(meta["identifier"].startswith("mobi-"))
        self.assertEqual(meta["cover"], "images/img00002.jpg")
        self.assertEqual(len(texts), 2, "pagebreak splits into two chapters")
        self.assertEqual(" ".join(texts).split(), expected_words(SAMPLE_HTML.encode("cp1252"), "cp1252"))
        self.assertIn("\u201cquoted\u201d", texts[0])
        self.assertIn("\u263a", texts[0])
        # The reader decodes GIF itself, so MOBI images keep their bytes.
        self.assertEqual(images["OEBPS/images/img00001.gif"], build_gif(5, 6, GIF_PALETTE, GIF_INDICES, transparent=3))
        self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub.tmp")))

    def test_utf8_book_and_invalid_sequences(self):
        markup = "<p>na\u00efve caf\u00e9 \u2014 \u65e5\u672c\u8a9e \U0001F600</p>".encode() + b"<p>bad \xff\xc3 x \xe2\x82</p>"
        src = self.write("utf8.azw", build_mobi(markup, encoding=65001, title="T\u00eftle"))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        meta, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertEqual(meta["title"], "T\u00eftle")
        self.assertIn("na\u00efve caf\u00e9 \u2014 \u65e5\u672c\u8a9e \U0001F600", texts[0])
        self.assertIn("bad \ufffd\ufffd x \ufffd", texts[0])

    def test_uncompressed_book_and_long_unsplittable_flow(self):
        # One never-closed <div> with ~700 KB of text: the hard limit must split mid-flow
        # and re-open the tag in the next chapter without losing text.
        sentence = "Word%05d lorem ipsum dolor sit amet. "
        body = "".join(sentence % i for i in range(18000))
        markup = ("<div><i>" + body).encode()
        src = self.write("long.prc", build_mobi(markup, compression=1))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertGreaterEqual(len(texts), 2)
        self.assertEqual(" ".join(texts).split(), body.split())

    def test_untitled_book_leaves_title_to_the_reader(self):
        # No title in the book: the EPUB stays untitled (the reader shows the current file
        # name), so a renamed file never keeps a stale name, and chapters without a
        # heading get language-neutral numbers.
        src = self.write("untitled.mobi", build_mobi(b"<p>one</p><mbp:pagebreak/><p>two</p>", title=""))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        meta, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertFalse(meta["title"])
        self.assertEqual(texts, ["one", "two"])
        with zipfile.ZipFile(os.path.join(cache, "converted.epub")) as z:
            ncx = ET.fromstring(z.read("OEBPS/toc.ncx"))
        labels = [t.text for t in ncx.iter("{http://www.daisy.org/z3986/2005/ncx/}text")][1:]
        self.assertEqual(labels, ["1", "2"])

    def test_zero_length_records_convert(self):
        src = self.write("zero.mobi", self.sample(zero_length_records=True))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        check_epub(self, os.path.join(cache, "converted.epub"))

    def test_tag_parser_terminates_on_stray_slashes_and_unterminated_tags(self):
        markup = b"<p>start</p><hr / ><hr/ /><p / / >mid</p><div a=\"b\" / c>x</div><p attr=\"never closed"
        src = self.write("loop.mobi", build_mobi(markup))
        cache = os.path.join(self.dir, "cache")
        result = convert(src, cache)  # a hang fails through the subprocess timeout
        self.assertEqual(result["result"], "Ok")
        _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertEqual(" ".join(texts).split(), ["start", "mid", "x"])

    def test_deep_nesting_is_flattened(self):
        markup = b"<div>" * 5000 + b"deep" + b"</div>" * 5000
        src = self.write("deep.mobi", build_mobi(markup))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertEqual(texts, ["deep"])

    def test_refusals(self):
        cases = {
            "drm.mobi": (self.sample(encryption=2), "Drm"),
            "kf8.azw3": (self.sample(version=8), "Unsupported"),
            "huge.mobi": (self.sample(text_length=100 * 1024 * 1024), "Unsupported"),
            "random.mobi": (os.urandom(4096), "Unsupported"),
            "empty.mobi": (b"", "Unsupported"),
        }
        valid = self.sample()
        cases["trunc50.mobi"] = (valid[:50], "Unsupported")
        cases["trunc100.mobi"] = (valid[:100], "Unsupported")
        cases["trunc_half.mobi"] = (valid[:len(valid) // 2], "Unsupported")
        bad_offsets = bytearray(valid)
        struct.pack_into(">I", bad_offsets, 78 + 8 * 2, 0x7FFFFFFF)  # record 2 starts past EOF
        cases["offset_past_end.mobi"] = (bytes(bad_offsets), "Unsupported")
        decreasing = bytearray(valid)
        struct.pack_into(">I", decreasing, 78 + 8 * 1, 10)  # record 1 starts before record 0
        cases["offset_decreasing.mobi"] = (bytes(decreasing), "Unsupported")
        huff = bytearray(valid)
        rec0 = struct.unpack_from(">I", valid, 78)[0]
        struct.pack_into(">H", huff, rec0, 17480)  # HUFF/CDIC compression with no HUFF record
        cases["huff_without_cdic.mobi"] = (bytes(huff), "Unsupported")
        # Nine 1 MB CDIC records: a dictionary can address only 128 KB of each, and the set is capped.
        cdic = bytearray(1000 * 1024)
        cdic[0:4] = b"CDIC"
        struct.pack_into(">I", cdic, 12, 8)
        huff_rec = bytearray(24 + 1024 + 256)
        huff_rec[0:4] = b"HUFF"
        struct.pack_into(">II", huff_rec, 8, 24, 24 + 1024)
        cases["cdic_hoard.mobi"] = (pdb_book([raw_record0(17480, 100, 1, huff_rec=2, huff_count=10), b"\0" * 16,
                                              bytes(huff_rec)] + [bytes(cdic)] * 9), "Unsupported")
        for name, (data, expected) in cases.items():
            with self.subTest(name):
                src = self.write(name, data)
                cache = os.path.join(self.dir, "cache_" + name)
                self.assertEqual(convert(src, cache)["result"], expected)
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub")))
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub.tmp")))

    def test_huff_cdic_book_decodes_exactly(self):
        # Multi-record HUFF/CDIC text with nested phrases, five CDIC records and codes whose
        # maxcode wraps past 32 bits, plus the TBS and multibyte trailers Kindlegen writes.
        words = "the and of to in that was he for it with as his on be at by had not are but from".split()
        codec = HuffCodec([w + " " for w in words], nested=["the quick brown fox ", "Chapter "])
        body = "".join(f"<p>Chapter {i}. The quick brown fox jumps over the lazy dog, and the {w} "
                       f"caf\u00e9 \u2014 na\u00efve \u65e5\u672c.</p>" for i, w in enumerate(words * 40))
        markup = ("<html><body>" + body + "</body></html>").encode()
        for flags in (1, 3, 7):
            with self.subTest(extra_flags=flags):
                src = self.write(f"huff{flags}.mobi", build_mobi(markup, encoding=65001, compression=17480,
                                                                  huff=codec, extra_flags=flags))
                cache = os.path.join(self.dir, f"cache_huff{flags}")
                self.assertEqual(convert(src, cache)["result"], "Ok")
                _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
                self.assertEqual(" ".join(texts).split(), expected_words(markup, "utf-8"))

    def test_trailing_entries_are_stripped(self):
        # Records cut mid UTF-8 sequence carry the overlap bytes, then TBS entries: all must go.
        text = "".join(f"<p>{i} \u00e9\u00e8 \u65e5\u672c\u8a9e \U0001F600 words</p>" for i in range(900)).encode()
        for compression in (1, 2):
            for flags in (1, 3, 7):
                with self.subTest(compression=compression, extra_flags=flags):
                    src = self.write(f"tbs{compression}{flags}.mobi",
                                     build_mobi(text, encoding=65001, compression=compression, extra_flags=flags))
                    cache = os.path.join(self.dir, f"cache_tbs{compression}{flags}")
                    self.assertEqual(convert(src, cache)["result"], "Ok")
                    _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
                    self.assertEqual(" ".join(texts).split(), expected_words(text, "utf-8"))

    def test_fuzzed_mobi_never_crashes(self):
        codec = HuffCodec(["the ", "and "], nested=["the quick "])
        seeds = {"seed.mobi": self.sample(),
                 "seed_huff.mobi": build_mobi(SAMPLE_HTML.encode("utf-8"), encoding=65001, compression=17480,
                                              huff=codec, extra_flags=7,
                                              images=[build_gif(5, 6, GIF_PALETTE, GIF_INDICES)], cover_index=0)}
        for name, data in seeds.items():
            with self.subTest(name):
                src = self.write(name, data)
                work = os.path.join(self.dir, "fuzz_" + name)
                os.mkdir(work)
                out = run("fuzz", src, work, 1000, 1234, timeout=900, budget=MOBI_HEAP_BUDGET).decode()
                self.assertTrue(out.startswith("fuzz-done"), out)
                print(out.strip(), file=sys.stderr)
                check_fuzz_outputs(self, work)


# ---------------------------------------------------------------- streaming MOBI


class Lcg:
    """Deterministic numbers for generated books, the same on every Python version."""

    def __init__(self, seed):
        self.x = seed

    def below(self, n):
        self.x = (self.x * 6364136223846793005 + 1442695040888963407) % (1 << 64)
        return (self.x >> 33) % n


# Markup that must survive being cut anywhere by a record boundary: tags with attributes, named,
# numeric, unknown and unterminated entities, a comment, UTF-8 of every length and a bad sequence.
SPLIT_CONSTRUCTS = [
    '<p align="center">', '<img recindex="00001">', "</div>", "<!-- note -->", "<mbp:pagebreak/>",
    "&eacute;", "&#8212;", "&#x263A;", "&bogus;", "&#12345 ", "&amp", "\u00e9", "\u2014", "\U0001F600",
]


def story_block(k, encoding, images, size=4096):
    """Block k of a generated book: `size` bytes of chapter markup, cut nowhere inside a construct."""
    r = Lcg(k * 7919 + 17)
    uni = encoding == 65001
    enc = "utf-8" if uni else "cp1252"
    parts = []
    if r.below(4) == 0:
        parts.append(f"<mbp:pagebreak/><h2>Chapter {k} &mdash; caf\u00e9</h2>")
    if r.below(9) == 0:
        parts.append("<div><i>")  # never closed: the chapter can only split at its hard limit
    words = "light dark river stone \u00e9t\u00e9 na\u00efve \u2018quoted\u2019 caf\u00e9".split()
    if uni:
        words += ["\u65e5\u672c\u8a9e", "\U0001F600", "\u0436\u0443\u043a"]
    while True:
        kind = r.below(10)
        text = " ".join(words[r.below(len(words))] for _ in range(5 + r.below(40)))
        if kind == 0:
            p = f'<p align="{["center", "right", "left", "justify", "middle"][r.below(5)]}">{text}</p>'
        elif kind == 1:
            # Links by text offset, far forward and far back: stripped, their text kept.
            p = f"<p>See <a filepos={r.below(30_000_000):010d}>section {r.below(99)}</a> and " \
                f'<a href="#filepos{r.below(1000)}">back</a>.</p>'
        elif kind == 2 and images:
            p = f'<p><img recindex="{1 + r.below(images + 1):05d}"> {text}</p>'
        elif kind == 3:
            p = f"<p>Fish &amp; chips &lt;tag&gt; &eacute;t&eacute; &#8212; &#x263A; &bogus; &#;{text}</p>"
        elif kind == 4:
            p = f"<blockquote><p><b>{text}</b> <font size=2>{text}</font><br><hr/><xyz>{text}</xyz></blockquote>"
        elif kind == 5:
            p = f"<!-- comment {k} --><h3>{text}</h3><p>{text}</p>"
        else:
            p = f"<p>{text}</p>"
        data = "".join(parts + [p]).encode(enc, errors="replace")
        if len(data) > size - 64:
            break
        parts.append(p)
    data = "".join(parts).encode(enc, errors="replace")
    return data + b" " * (size - len(data))


def large_book(megabytes, compression, encoding, images):
    """A book of `megabytes` MB of text from 48 distinct 4 KB blocks, with `images` image records."""
    pool = [story_block(k, encoding, images) for k in range(48)]
    order = Lcg(megabytes * 131 + compression)
    text = b"".join(pool[order.below(len(pool))] for _ in range(megabytes * 256))
    imgs = []
    for n in range(images):
        if n % 3 == 0:
            imgs.append(build_gif(5, 6, GIF_PALETTE, GIF_INDICES))
        else:
            imgs.append(b"\xff\xd8\xff\xe0" + bytes([n]) * (1000 + 3000 * n))
    huff = None
    if compression == 17480:
        huff = HuffCodec(["the ", "and ", "light ", "dark ", "river ", "stone ", "<p>", "</p>"], nested=["</p><p>"])
    return build_mobi(text, encoding=encoding, compression=compression, huff=huff, images=imgs,
                      cover_index=0 if images else None, extra_flags=3)


def boundary_text(encoding):
    """Each of SPLIT_CONSTRUCTS cut by a 4096-byte record boundary at every offset."""
    enc = "utf-8" if encoding == 65001 else "cp1252"
    text = bytearray(b"<p>")
    for construct in SPLIT_CONSTRUCTS:
        c = construct.encode(enc, errors="replace")
        for k in range(1, len(c)):
            while len(text) % 4096 != 4096 - k:
                text += b"x" if len(text) % 7 else b" "
            text += c + b" words "
    return bytes(text)


def hard_limit_books():
    """Chapters that reach their limits in different ways, with the cut shifted byte by byte."""
    books = {}
    for shift in range(0, 6):
        pad = "x" * shift
        # One flow with no block boundary: split at the first space past the hard limit.
        books[f"flow_{shift}"] = ("<div><i>" + pad + "word " * 140000).encode()
        # No space at all: split once the slack past the hard limit is used up.
        books[f"nospace_{shift}"] = ("<div>" + pad + "y" * 700000).encode()
        # Paragraphs: split at the first block opened past the soft limit.
        books[f"paras_{shift}"] = b"".join(b"<p>" + b"z" * (97 + shift) + b"</p>" for _ in range(7000))
        # Entities and tags right where the slack runs out.
        books[f"amp_{shift}"] = ("<p>" + pad + "&amp;" * 140000).encode()
    return books


def epub_entries(path):
    """The EPUB's entries in order, with the package identifier (it names the source bytes) masked."""
    with zipfile.ZipFile(path) as z:
        out = []
        for info in z.infolist():
            data = z.read(info)
            if info.filename.endswith(".opf"):
                data = re.sub(rb"mobi-[0-9a-f]{8}", b"mobi-ID", data)
            out.append((info.filename, data))
        return out


# SHA-256 of the EPUBs the converter at c6c701e1 (the last that held the whole text) wrote for the
# generated books: the streaming converter writes the same bytes. MobiToEpub::VERSION 6.
GOLDEN = {
    "amp_0.mobi": "c230aee6d3b401c5ef38fea84e5c4e80d96c76e458cd94a45bd6a7865a82af7f",
    "amp_1.mobi": "6c6077827fe9ef110489f1b8f0aa9f3e26760feceb45ecb5e784e88693876870",
    "amp_2.mobi": "3d1faf50c1f5a051cdeb3c95302f38ba978cf36b32b60dd84c839ece47b102ee",
    "amp_3.mobi": "fc9732f86d27e26a87dea5ba718bb80a4740973e2bcaded090aef146fdfd85a7",
    "amp_4.mobi": "a8db85eb2f1e936e8605656f1ea35a63b9bf48948841ed155eba7310cec58cc4",
    "amp_5.mobi": "d47d1fe4095f40f70523e80ffa590fcf5a71091ef8dcb9188fa22f8e68c126f4",
    "big_rec0.mobi": "7e883f6f4611b018defb5e1832986a4edbda326344ddde9a2f23eb7cac2d45fd",
    "boundary_1252_1.mobi": "fa8a9988be6a37a3f682a89ccb422461478bd014280a54c1e5011ba1c0d45082",
    "boundary_1252_17480.mobi": "6c415c72bc62c003689173a61495c74336c39e22785a17a888285c161356475d",
    "boundary_1252_2.mobi": "84458fd00a24fa8ce21634f85384e88f81592fede21a3d5eb24115b6d04b5e93",
    "boundary_65001_1.mobi": "de072debe77de509670a1d78ec488983f1412156ca779b20ec8c2d9960fe60e5",
    "boundary_65001_17480.mobi": "308649464507bf6bd27dd053d0dce92c4b0a185362a13941667ab22c074298d1",
    "boundary_65001_2.mobi": "9515c68d815e106c9095f771d8418379fb404b24ba8619993dc4286f1348bdbc",
    "bounds.mobi": "d38df5ea45d180fed72a71f8326522f2fe575d3e3be65bc56281681cf61b0580",
    "comment.mobi": "51d2acd3270b59321935180c9bd54779e7a134dbf41068522f671945888885fe",
    "declared_1.mobi": "e28a433146eccc74d965f8e9bd252cecb28a1d71c216681c006652b65659eb52",
    "declared_2.mobi": "08744d2f8d8fcbe5fcb9f6dd48b008bd6de9cc74e4400f731db062109a1d1514",
    "digits.mobi": "480dd48d260ae0a064bfc9e872be46b09c944164918d5a6ba00e3ec407b916a2",
    "flow_0.mobi": "18bcaf1b9e0bf428fffb0b07957c9de667865175c52b715a3e4bc44c893d0e27",
    "flow_1.mobi": "e6becf155848d470dc0e2d93639aa75822d8024aa380e149bd23ef11e66e86b6",
    "flow_2.mobi": "6dc0cef0fc32c80dc4b73dc15f22ed7dbfeee99c883304f6245bc161257cb8cb",
    "flow_3.mobi": "b73daba7f7cbb108329c22cd2883afc03d5c8a2d81b15b80c3ea89eec776bf79",
    "flow_4.mobi": "e4e2247f37147f09e0aa41bce7f9ebe51363d1ac9159eee9a3ffe3015faee2d0",
    "flow_5.mobi": "76684758df7faf619c00aab0fa33876b841588d89b5385dc5a600a772d96d65b",
    "large_10mb_17480_7img.mobi": "ab7546b3ef34990077ce410adafde0cc84c53bdb0e6dcb5dd9fbcd2a0e33d11c",
    "large_10mb_1_0img.mobi": "6d1cb0ebeaa8f8964c812429850691968fcbe989cafb118ba5afce435eb9fd18",
    "large_10mb_2_0img.mobi": "c5bdba9775d85e834a85e01259ba3b3425ca179cf7c5ffd81a61b2714030566d",
    "large_20mb_17480_0img.mobi": "128c720600409466449a7eed7b33786b56b4d0adf459689d91c331f8c5895faf",
    "large_20mb_1_7img.mobi": "fdae7a8d1409954f13b7c766b7a974de7c4628e6a9e74f56110dfb9d9bc28160",
    "large_20mb_2_7img.mobi": "065d3d46cddf9ffd8aa09ae8b1fce398cae5be3efbb05ba137e17515f9aed308",
    "large_5mb_17480_0img.mobi": "5c2c41acd367392d2b1b64b0812c3854d741144edee2a6dd5203ecce641f98d9",
    "large_5mb_1_7img.mobi": "2d24c6d667a00289f61f51d641f4884a89958634e55688c976de15cacc3e66c5",
    "large_5mb_2_7img.mobi": "8e3d46e7d750f3bcf276c8cabb6bda63b0f9d95befea76055027b313e5debba4",
    "nospace_0.mobi": "6cde822653144e40e5e94bcbc3c4cba675a90996fac80086d246f66245c5805c",
    "nospace_1.mobi": "f9ee7fe3dcc745ec94019d210b52ae8e834768701d5e21a9a48c21a1475c2d3d",
    "nospace_2.mobi": "eed99589446cfc3bece874e9521649abcf03ded8248f8a5c1afb6430f09358fc",
    "nospace_3.mobi": "5394cecdfb01f3e5cbccc640730d8646cade46b9b5f194d36c7fe03ebbf681bf",
    "nospace_4.mobi": "787cf7c2a69c4496fdd24b07b3c12bfb8940bf09d35bf3ee62fcdd65af87bdb4",
    "nospace_5.mobi": "057ddcb25d9b6fee8c4111d4f1e4afb6f568e0838a63f91b6b3042d61ce77214",
    "oversized_1.mobi": "06f59b3619a687bfb2f8f31cbbc22e058ad339c92b89a7ed455ed36d508c26a9",
    "oversized_2.mobi": "326166b844af30f594b10c310c6be30287cce8bf76fea34632061ce6d665f0bc",
    "paras_0.mobi": "889613b89aac56c9e1047bbdd4da7ac0033858f93025093739106f040b159068",
    "paras_1.mobi": "5f8bc26725c8890a23db65723a044d7bba99754d0dff7c6166a6a04e00c05c60",
    "paras_2.mobi": "507eb668c7f5e1daa4a294a318181db5d074e33d2ea28a5784be21abdca1234f",
    "paras_3.mobi": "617b3cf44920046d0d2f3dba165ae3151069ab8fd9553058dc7eb1e6814a4b4c",
    "paras_4.mobi": "718bf3b6f28feae0f5625ce8d24318ea9aea4e92e31610b55b28d0e2f7766a41",
    "paras_5.mobi": "8165a8b3bac1a601d4fcec6339a8e625a190ce10fcb3f94d089fa4018c69e9f8",
    "recsize_17480_4096.mobi": "f8faa31f94b02a1d6427c8ebfda0bbc7cec4251c24ac760e02776b514fed5245",
    "recsize_1_4096.mobi": "5c513b03aa237ea900c84f334bc701ac2af80fbee1dc2de5ff068353e62ddf32",
    "recsize_2_4096.mobi": "dd8cc359c73a51d00691b56281174ec2eb557aeb58769e2799df041d8fdcf288",
}


class StreamingMobiTests(unittest.TestCase):
    """The MOBI converter reads the text one record at a time: memory stays within MOBI_HEAP_BUDGET
    whatever the length of the book, and the EPUB is the one the whole-text converter wrote."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def convert_book(self, name, data, golden=True):
        src = os.path.join(self.dir, name)
        with open(src, "wb") as f:
            f.write(data)
        cache = os.path.join(self.dir, "cache_" + name)
        result = convert(src, cache, timeout=600)
        self.assertEqual(result["result"], "Ok", name)
        self.assertLessEqual(int(result["peak"]), MOBI_HEAP_BUDGET, name)
        epub = os.path.join(cache, "converted.epub")
        digest = hashlib.sha256(read_bytes(epub)).hexdigest()
        if os.environ.get("BOOKCONV_PRINT_DIGESTS"):
            if golden:
                print(f'    "{name}": "{digest}",', file=sys.stderr)
        elif golden:
            self.assertEqual(digest, GOLDEN.get(name), f"{name}: not the EPUB the whole-text converter wrote")
        os.remove(src)
        return result, epub

    def test_large_books_stay_within_the_budget(self):
        # 5, 10 and 20 MB of text, more than the budget, for each compression, with and without images.
        for mi, megabytes in enumerate((5, 10, 20)):
            for ci, compression in enumerate((2, 17480, 1)):
                images = 7 if (mi + ci) % 2 == 0 else 0
                encoding = 65001 if ci != 1 or mi == 1 else 1252
                name = f"large_{megabytes}mb_{compression}_{images}img.mobi"
                with self.subTest(name):
                    result, epub = self.convert_book(name, large_book(megabytes, compression, encoding, images))
                    meta, texts, names, imgs = check_epub(self, epub)
                    self.assertGreater(len(texts), megabytes * 1024 // 340, "the hard limit bounds a chapter")
                    self.assertEqual(len(imgs), images, name)
                    self.assertGreater(int(result["progress_calls"]), megabytes * 1024 // 256)
                    os.remove(epub)

    def test_constructs_cut_by_a_record_boundary(self):
        for encoding in (65001, 1252):
            for compression in (2, 17480, 1):
                name = f"boundary_{encoding}_{compression}.mobi"
                with self.subTest(name):
                    text = boundary_text(encoding)
                    huff = HuffCodec(["words "], nested=["xxxxxxx"]) if compression == 17480 else None
                    data = build_mobi(text, encoding=encoding, compression=compression, huff=huff, extra_flags=7,
                                      images=[build_gif(5, 6, GIF_PALETTE, GIF_INDICES)])
                    result, epub = self.convert_book(name, data)
                    # Each record is read once: a construct cut by a boundary is still in the window.
                    self.assertLess(int(result["read_bytes"]), len(data) + 256 * 1024)
                    _, texts, _, _ = check_epub(self, epub)
                    # A reference without its ';' stays text here, where HTML would read it anyway.
                    literal = text.replace(b"&#12345 ", b"&amp;#12345 ").replace(b"&amp ", b"&amp;amp ")
                    self.assertEqual(" ".join(texts).split(),
                                     expected_words(literal, "utf-8" if encoding == 65001 else "cp1252"))

    def test_record_size_never_changes_the_epub(self):
        # The same text in records of 1 to 4096 bytes: every tag, entity and character is cut at
        # every offset, and a run of digits after "&#" spans many records before it turns out not
        # to be a reference.
        markup = (SAMPLE_HTML + "<p>&#" + "1" * 300 + " &#x" + "f" * 300 + " &#12;&#x;&#;</p>" +
                  "<p>\u65e5\u672c\u8a9e \U0001F600 \u00e9</p>").encode() + b"<p>bad \xff\xc3 x \xe2\x82</p>"
        # A bad UTF-8 lead looks three bytes ahead, so the '&' after it can start a token in the
        # older record of the window, followed by digits that run past both.
        markup += b"<p>" + b"".join(b" " * k + b"\xe2&#" + b"1" * 200 + b" x" for k in range(4)) + b"</p>"
        images = [build_gif(5, 6, GIF_PALETTE, GIF_INDICES), b"\xff\xd8\xff\xe0" + b"\x00" * 40]
        codec = HuffCodec(["the ", "and "], nested=["the quick "])
        for compression in (1, 2, 17480):
            reference = None
            for record_size in (4096, 1, 2, 3, 7, 61):
                name = f"recsize_{compression}_{record_size}.mobi"
                with self.subTest(name):
                    data = build_mobi(markup, encoding=65001, compression=compression, record_size=record_size,
                                      huff=codec if compression == 17480 else None, images=images, cover_index=1,
                                      extra_flags=3)
                    _, epub = self.convert_book(name, data, golden=record_size == 4096)
                    entries = epub_entries(epub)
                    reference = reference or entries
                    self.assertEqual(entries, reference, name)

    def test_long_digit_run_is_read_again(self):
        # "&#" and 300,000 digits with no ';': the '&' is text and the digits are read again from
        # just after it, 73 records back.
        body = b"<p>before &#" + b"7" * 300000 + b" after</p>"
        _, epub = self.convert_book("digits.mobi", build_mobi(body, compression=2))
        _, texts, _, _ = check_epub(self, epub)
        self.assertEqual(" ".join(texts).split(), ["before", "&#" + "7" * 300000, "after"])

    def test_chapters_at_the_limits(self):
        for name, text in hard_limit_books().items():
            with self.subTest(name):
                _, epub = self.convert_book(name + ".mobi", build_mobi(text, compression=1))
                sizes = {n: len(z) for n, z in epub_entries(epub) if n.endswith(".xhtml")}
                self.assertGreaterEqual(len(sizes), 2, name)
                self.assertLess(max(sizes.values()), 340 * 1024, name)

    def test_every_table_at_its_bound(self):
        # 65535 PDB records, 9999 chapters with 64-character headings, 2000 images and a text record
        # of 128 KB: each table the converter keeps at its largest, together, within the budget.
        chapters = []
        for c in range(9999):
            img = b'<img recindex="%d">' % (c + 1) if c < 2000 else b""
            chapters.append(b"<h1>%05d " % c + b"H" * 70 + b"</h1><p>" + b"w " * 40 + img + b"</p>")
        text = b"<mbp:pagebreak/>".join(chapters)
        images = [b"\xff\xd8\xff\xe0" + struct.pack(">H", i) for i in range(2000)]
        count = 65535 - 1 - len(images)
        first = 65536  # one record of 64 KB of text and 64 KB the decoder never reaches
        rest = text[first:]
        step = -(-len(rest) // (count - 1))
        recs = [text[:first] + b"\0" * (2 * 65536 + 16 - first)] + \
            [rest[i * step:(i + 1) * step] for i in range(count - 1)]
        data = pdb_book([raw_record0(1, len(text), count, first_image=1 + count)] + recs + images)
        result, epub = self.convert_book("bounds.mobi", data)
        with zipfile.ZipFile(epub) as z:
            names = z.namelist()
        self.assertEqual(sum(n.endswith(".xhtml") for n in names), 9999)
        self.assertEqual(sum("/images/" in n for n in names), 2000)

    def test_text_stops_at_its_declared_length(self):
        # Records holding more than the header's text length: the text ends where the header says.
        text = "".join(f"<p>{i} words \u00e9</p>" for i in range(3000)).encode()
        for compression in (1, 2):
            cut = len(text) - 5000
            name = f"declared_{compression}.mobi"
            with self.subTest(name):
                _, epub = self.convert_book(name, build_mobi(text, encoding=65001, compression=compression,
                                                             text_length=cut))
                _, texts, _, _ = check_epub(self, epub)
                self.assertEqual(" ".join(texts).split(), expected_words(text[:cut], "utf-8"))

    def test_long_comment_reports_progress(self):
        # A comment that never ends: 3 MB of text with no output, read in 4 KB records. Progress
        # still comes every 64 KB of text, for the watchdog and the Back key.
        body = b"<p>start</p><!-- " + b"hidden words " * (3 * 1024 * 1024 // 13)
        result, epub = self.convert_book("comment.mobi", build_mobi(body, compression=1))
        self.assertGreater(int(result["progress_calls"]), 3 * 1024 // 64)

    def test_chapters_past_the_cap_are_refused(self):
        body = b"<mbp:pagebreak/>".join(b"<p>" + b"x" * 130 + b"</p>" for _ in range(10000))
        src = os.path.join(self.dir, "10000.mobi")
        with open(src, "wb") as f:
            f.write(text_book(body))
        self.assertEqual(convert(src, os.path.join(self.dir, "c10000"))["result"], "Unsupported")

    def test_oversized_text_records(self):
        # Records past what their decoder can use (1 MB of PalmDOC or plain text with 64 KB of
        # text each, trailing entries at the end): read only as far as the decoder can go. The
        # text barely compresses, so PalmDOC needs about 1.5 record bytes per byte of text.
        r = Lcg(5)
        letters = bytes(range(0x61, 0x7B)) + bytes(range(0xC0, 0x100))
        body = bytes(letters[r.below(len(letters))] if i % 9 else 0x20 for i in range(200000))
        text = b"<p>" + body + b"</p>"
        for compression in (1, 2):
            recs = []
            for i in range(0, len(text), 65536):
                chunk = text[i:i + 65536]
                stored = chunk if compression == 1 else palmdoc_compress(chunk)
                # Padding the decoder never reaches, a multibyte trailer, then a trailing entry.
                recs.append(stored + b"\x01" * (1000 * 1024 - len(stored)) + b"\x04" + trailing_entry(b"tbs"))
            rec0 = bytearray(raw_record0(compression, len(text), len(recs), encoding=1252))
            struct.pack_into(">H", rec0, 0xF2, 3)
            name = f"oversized_{compression}.mobi"
            with self.subTest(name):
                result, epub = self.convert_book(name, pdb_book([bytes(rec0)] + recs))
                _, texts, _, _ = check_epub(self, epub)
                self.assertEqual(" ".join(texts).split(), body.decode("cp1252").split())
                self.assertLess(int(result["peak"]), 1024 * 1024)
                if compression == 2:
                    self.assertGreater(len(palmdoc_compress(text[:65536])), 65536, "the test needs a dense record")

    def test_large_record0_is_released(self):
        # Record 0 padded to 1 MB: read whole while loading (1 MB of peak), then not kept for the
        # conversion (another half megabyte).
        rec0 = raw_record0(1, 9, 1) + b"\0" * (1000 * 1024)
        result, _ = self.convert_book("big_rec0.mobi", pdb_book([rec0, b"<p>hi</p>"]))
        self.assertLess(int(result["peak"]), 1300 * 1024)

    def test_cdic_total_is_capped(self):
        # A HUFF/CDIC book with unused CDIC records of 128 KB after its real ones: 15 of them keep
        # the dictionary under its 2 MB cap and the book converts; 17 go over and it is refused.
        for pads, expected in ((15, "Ok"), (17, "Unsupported")):
            codec = HuffCodec(["the "])
            real = codec.cdic_records()
            pad = b"CDIC" + struct.pack(">III", 16, 0, codec.code_bits) + b"\0" * (128 * 1024)
            codec.cdic_records = lambda real=real, pad=pad, pads=pads: real + [pad] * pads
            data = build_mobi(b"<p>the text of the book</p>", encoding=65001, compression=17480, huff=codec)
            src = os.path.join(self.dir, f"cdic_{pads}.mobi")
            with open(src, "wb") as f:
                f.write(data)
            with self.subTest(pads=pads):
                # The dictionary itself is what this book holds: give it room past MOBI_HEAP_BUDGET.
                result = convert(src, os.path.join(self.dir, f"c_cdic_{pads}"), budget=4 << 20)
                self.assertEqual(result["result"], expected)

    def test_every_refused_allocation_fails_the_book(self):
        # Each nothrow allocation of a conversion refused in turn: NoMemory and nothing cached.
        gif = build_gif(5, 6, GIF_PALETTE, GIF_INDICES)
        codec = HuffCodec(["the ", "and "], nested=["the quick "])
        books = {"alloc_cp1252.mobi": build_mobi(SAMPLE_HTML.encode("cp1252"), images=[gif], cover_index=0,
                                                 record_size=512),
                 "alloc_huff.mobi": build_mobi(SAMPLE_HTML.encode(), encoding=65001, compression=17480, huff=codec,
                                               images=[gif], cover_index=0, extra_flags=3)}
        for name, data in books.items():
            src = os.path.join(self.dir, name)
            with open(src, "wb") as f:
                f.write(data)
            clean = convert(src, os.path.join(self.dir, "clean_" + name))
            self.assertEqual(clean["result"], "Ok")
            allocs = int(clean["allocs"])
            self.assertGreater(allocs, 10)
            for n in range(1, allocs + 1):
                with self.subTest(name=name, failalloc=n):
                    cache = os.path.join(self.dir, f"a_{name}_{n}")
                    self.assertEqual(convert(src, cache, f"failalloc={n}")["result"], "NoMemory")
                    self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub")))
                    self.assertFalse(os.path.exists(os.path.join(cache, "converted.tag")))

    def test_small_heaps_fail_cleanly(self):
        # Heaps too small for the conversion: NoMemory and nothing cached, or the same EPUB. Never
        # an unchecked allocation (the harness aborts on one).
        gif = build_gif(5, 6, GIF_PALETTE, GIF_INDICES)
        codec = HuffCodec(["the ", "and "], nested=["the quick "])
        books = {"small_cp1252.mobi": build_mobi(SAMPLE_HTML.encode("cp1252"), images=[gif], cover_index=0),
                 "small_huff.mobi": build_mobi(SAMPLE_HTML.encode(), encoding=65001, compression=17480, huff=codec,
                                               images=[gif], cover_index=0, extra_flags=3)}
        for name, data in books.items():
            src = os.path.join(self.dir, name)
            with open(src, "wb") as f:
                f.write(data)
            reference = read_bytes(os.path.join(self.convert_book(name, data, golden=False)[1]))
            with open(src, "wb") as f:
                f.write(data)
            outcomes = set()
            for budget in range(16 << 10, 720 << 10, 8 << 10):
                with self.subTest(name=name, budget=budget):
                    cache = os.path.join(self.dir, f"c_{name}_{budget}")
                    result = convert(src, cache, budget=budget)["result"]
                    outcomes.add(result)
                    epub = os.path.join(cache, "converted.epub")
                    if result == "Ok":
                        self.assertEqual(read_bytes(epub), reference)
                    else:
                        self.assertEqual(result, "NoMemory")
                        self.assertFalse(os.path.exists(epub))
            self.assertEqual(outcomes, {"Ok", "NoMemory"}, name)



class CacheAndIdentityTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, data):
        path = os.path.join(self.dir, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def tagged(self, cache):
        return os.path.exists(os.path.join(cache, "converted.tag"))

    def test_cached_conversion_is_reused_and_invalidated(self):
        book = build_mobi(SAMPLE_HTML.encode("cp1252"), compression=1)
        src = self.write("book.mobi", book)
        cache = os.path.join(self.dir, "cache")
        first = convert(src, cache)
        self.assertEqual(first["result"], "Ok")
        self.assertGreater(int(first["progress_calls"]), 0)
        again = convert(src, cache)
        self.assertEqual((again["result"], again["progress_calls"]), ("Ok", "0"))

        # Same size, different bytes: a different book, so the content fingerprint forces a new
        # conversion and every derived file goes, the reading position included.
        with open(os.path.join(cache, "progress.bin"), "wb") as f:
            f.write(b"\x01\x00\x02\x00")
        os.makedirs(os.path.join(cache, "sections"))
        open(os.path.join(cache, "book.bin"), "wb").close()
        changed = bytearray(book)
        pos = changed.index(b"bright")
        changed[pos:pos + 6] = b"BRIGHT"
        self.write("book.mobi", bytes(changed))
        redo = convert(src, cache)
        self.assertEqual(redo["result"], "Ok")
        self.assertGreater(int(redo["progress_calls"]), 0)
        self.assertFalse(os.path.exists(os.path.join(cache, "sections")))
        self.assertFalse(os.path.exists(os.path.join(cache, "book.bin")))
        self.assertFalse(os.path.exists(os.path.join(cache, "progress.bin")))
        _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertIn("BRIGHT", texts[0])

        # A different converter version in the tag also forces a new conversion; the same book
        # keeps its position.
        with open(os.path.join(cache, "progress.bin"), "wb") as f:
            f.write(b"\x01\x00\x02\x00\x09\x00")
        self.bump_converter(cache)
        self.assertGreater(int(convert(src, cache)["progress_calls"]), 0)
        self.assertEqual(read_bytes(os.path.join(cache, "progress.bin")), b"\x01\x00\x02\x00\x09\x00")

    def bump_converter(self, cache, chapters=None):
        tag_path = os.path.join(cache, "converted.tag")
        with open(tag_path, "r+b") as f:
            tag = bytearray(f.read())
            tag[4] ^= 0x01
            if chapters is not None:
                struct.pack_into("<I", tag, 16, chapters)
            f.seek(0)
            f.write(tag)

    def test_converter_change_rescales_the_chapter(self):
        # Chapter 30 of 40 under the old converter is 75 % in; the new split has 4 chapters, so the
        # position moves to chapter 3, page 0 (the old page and text offset mean nothing there).
        book = build_mobi(b"<p>one</p><mbp:pagebreak/><p>two</p><mbp:pagebreak/><p>three</p><mbp:pagebreak/>"
                          b"<p>four</p>", compression=1)
        src = self.write("book.mobi", book)
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        with open(os.path.join(cache, "progress.bin"), "wb") as f:
            f.write(struct.pack("<HHHI", 30, 7, 12, 4000))
        self.bump_converter(cache, chapters=40)
        self.assertEqual(convert(src, cache)["result"], "Ok")
        self.assertEqual(read_bytes(os.path.join(cache, "progress.bin")), struct.pack("<HH", 3, 0))
        # The end of the book (chapter == chapter count) stays the end.
        with open(os.path.join(cache, "progress.bin"), "wb") as f:
            f.write(struct.pack("<HH", 40, 0))
        self.bump_converter(cache, chapters=40)
        self.assertEqual(convert(src, cache)["result"], "Ok")
        self.assertEqual(read_bytes(os.path.join(cache, "progress.bin")), struct.pack("<HH", 4, 0))

    def test_position_survives_an_unfinished_reconversion(self):
        # A reconversion that does not finish (Back, a sleep press, a read error, a power cut while
        # the folder is cleared, a tag that cannot be written) must not cost the reading position:
        # the next open converts again and still knows it belongs to this book.
        sentence = "Some filler text for a longer book. "
        src = self.write("big.mobi", build_mobi(("<p>" + sentence * 20000 + "</p>").encode()))
        cache = os.path.join(self.dir, "cache")
        progress, kept = os.path.join(cache, "progress.bin"), cache + ".progress"
        self.assertEqual(convert(src, cache)["result"], "Ok")
        tag = read_bytes(os.path.join(cache, "converted.tag"))
        pos = struct.pack("<HHHI", 3, 7, 12, 4000)

        def unfinished(option, expected, prepare):
            with self.subTest(option=option, prepare=prepare.__name__):
                with open(progress, "wb") as f:
                    f.write(pos)
                prepare()
                self.assertEqual(convert(src, cache, option)["result"], expected)
                self.assertEqual(convert(src, cache)["result"], "Ok")
                self.assertEqual(read_bytes(progress), pos)
                self.assertTrue(self.tagged(cache))
                self.assertFalse(os.path.exists(kept))

        def epub_missing():
            os.remove(os.path.join(cache, "converted.epub"))

        def new_converter():
            self.bump_converter(cache)

        for prepare in (epub_missing, new_converter):
            unfinished("cancel=50", "Cancelled", prepare)
        unfinished("failread=200", "ReadFailed", new_converter)
        unfinished("failopen=converted.tag", "Ok", new_converter)

        # Power lost while the folder was cleared: the position waits beside it with the identity
        # of its book, and the tag and EPUB are already gone.
        with open(kept, "wb") as f:
            f.write(tag + pos)
        for name in ("converted.tag", "converted.epub", "progress.bin"):
            os.remove(os.path.join(cache, name))
        again = convert(src, cache)
        self.assertEqual(again["result"], "Ok")
        self.assertGreater(int(again["progress_calls"]), 0)
        self.assertEqual(read_bytes(progress), pos)
        self.assertFalse(os.path.exists(kept))
        # ... or before anything was cleared: the conversion is redone, the position stays.
        with open(kept, "wb") as f:
            f.write(tag + pos)
        self.assertGreater(int(convert(src, cache)["progress_calls"]), 0)
        self.assertEqual(read_bytes(progress), pos)
        # The bare progress.bin an earlier firmware kept there, without an identity, belongs to the
        # folder's own book.
        with open(kept, "wb") as f:
            f.write(b"\x09\x00\x09\x00")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        self.assertEqual(read_bytes(progress), b"\x09\x00\x09\x00")
        # A position kept for a different book is not restored, and an unreadable copy is dropped.
        other = bytearray(tag)
        other[12] ^= 0xFF  # fingerprint
        for stray in (bytes(other) + pos, b"\x09"):
            with open(kept, "wb") as f:
                f.write(stray)
            convert(src, cache)
            self.assertFalse(os.path.exists(kept))
            self.assertFalse(os.path.exists(progress))

    def test_fingerprint_samples_the_whole_file(self):
        # Over 256 KB the fingerprint reads 32 spaced windows: a same-size change past the first
        # window must still be seen.
        text = "".join(f"<p>Paragraph {i} with some filler words in it.</p>" for i in range(9000)).encode()
        book = bytearray(build_mobi(text, compression=1))
        self.assertGreater(len(book), 300 * 1024)
        src = self.write("big.mobi", bytes(book))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        at = (len(book) // 32) * 20 + 10
        book[at] = ord("Q") if book[at] != ord("Q") else ord("R")
        self.write("big.mobi", bytes(book))
        self.assertGreater(int(convert(src, cache)["progress_calls"]), 0)

    def test_same_book_on_two_devices_converts_to_identical_epubs(self):
        # Positions sync as XPaths into the converted EPUB, so the same source must give the
        # same bytes wherever it lives, whatever it is called.
        gray = bytes(range(0, 256, 16))
        pdf_images = {0: [("Im1", b"<< /Type /XObject /Subtype /Image /Width 4 /Height 4 /ColorSpace /DeviceGray "
                                   b"/BitsPerComponent 8 /Filter /FlateDecode", zlib.compress(gray))]}
        books = {"mobi": build_mobi(SAMPLE_HTML.encode("cp1252"), images=[build_gif(5, 6, GIF_PALETTE, GIF_INDICES)]),
                 "pdf": build_pdf(PdfTests.PAGES[:3], images=pdf_images)}
        for ext, book in books.items():
            with self.subTest(ext):
                a = self.write("a." + ext, book)
                os.makedirs(os.path.join(self.dir, "other/dir"), exist_ok=True)
                b = self.write("other/dir/renamed." + ext, book)
                for src, cache in ((a, "ca" + ext), (b, "cb" + ext)):
                    self.assertEqual(convert(src, os.path.join(self.dir, cache))["result"], "Ok")
                self.assertEqual(read_bytes(os.path.join(self.dir, "ca" + ext, "converted.epub")),
                                 read_bytes(os.path.join(self.dir, "cb" + ext, "converted.epub")))

    def test_cancel_and_disk_full_leave_no_epub(self):
        sentence = "Some filler text for a longer book. "
        book = build_mobi(("<p>" + sentence * 20000 + "</p>").encode())
        src = self.write("big.mobi", book)
        for option, expected in (("cancel=50", "Cancelled"), ("cancel=0", "Cancelled"),
                                 ("diskfull=3000", "WriteFailed"), ("diskfull=200000", "WriteFailed")):
            with self.subTest(option):
                cache = os.path.join(self.dir, "cache_" + option.replace("=", "_"))
                self.assertEqual(convert(src, cache, option)["result"], expected)
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub")))
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub.tmp")))
                self.assertFalse(self.tagged(cache))
                # The next open converts normally.
                self.assertEqual(convert(src, cache)["result"], "Ok")

    def test_open_tag_and_rename_failures(self):
        book = build_mobi(SAMPLE_HTML.encode("cp1252"))
        src = self.write("book.mobi", book)
        # No tag: the book opens now and converts again next time.
        cache = os.path.join(self.dir, "c_tag")
        self.assertEqual(convert(src, cache, "failopen=converted.tag")["result"], "Ok")
        self.assertTrue(os.path.exists(os.path.join(cache, "converted.epub")))
        self.assertFalse(self.tagged(cache))
        self.assertGreater(int(convert(src, cache)["progress_calls"]), 0)
        self.assertTrue(self.tagged(cache))
        for option in ("failopen=converted.epub.tmp", "failrename=converted.epub"):
            with self.subTest(option):
                cache = os.path.join(self.dir, "c_" + option.split("=")[0])
                self.assertEqual(convert(src, cache, option)["result"], "WriteFailed")
                for name in ("converted.epub", "converted.epub.tmp", "converted.tag"):
                    self.assertFalse(os.path.exists(os.path.join(cache, name)), name)
                self.assertEqual(convert(src, cache)["result"], "Ok")

    def fault_sweep(self, src, option, counter):
        """Fails each read or write call of a clean conversion in turn. A conversion that still
        reports Ok must have produced the clean EPUB byte for byte, and the next open must end
        with that EPUB: a failure is never cached as a good conversion."""
        tag = os.path.basename(src) + "_" + option
        clean_cache = os.path.join(self.dir, "clean_" + tag)
        clean = convert(src, clean_cache)
        self.assertEqual(clean["result"], "Ok")
        reference = read_bytes(os.path.join(clean_cache, "converted.epub"))
        calls = int(clean[counter])
        self.assertGreater(calls, 3)
        outcomes = {}
        for n in range(1, calls + 1):
            cache = os.path.join(self.dir, f"sweep_{tag}_{n}")
            result = convert(src, cache, f"{option}={n}")["result"]
            outcomes[result] = outcomes.get(result, 0) + 1
            epub = os.path.join(cache, "converted.epub")
            if result == "Ok":
                self.assertEqual(read_bytes(epub), reference, f"{option}={n}")
            else:
                self.assertFalse(os.path.exists(epub), f"{option}={n}")
                self.assertFalse(self.tagged(cache), f"{option}={n}")
            self.assertEqual(convert(src, cache)["result"], "Ok", f"{option}={n}")
            self.assertEqual(read_bytes(epub), reference, f"{option}={n} then a clean open")
        return outcomes

    def test_single_read_or_write_error_is_never_cached(self):
        gray = bytes(range(0, 256, 16))
        pdf_images = {1: [("Im1", b"<< /Type /XObject /Subtype /Image /Width 4 /Height 4 /ColorSpace /DeviceGray "
                                   b"/BitsPerComponent 8 /Filter /FlateDecode", zlib.compress(gray))]}
        books = {"book.mobi": build_mobi(SAMPLE_HTML.encode("cp1252"), images=[
                     build_gif(5, 6, GIF_PALETTE, GIF_INDICES), b"\xff\xd8\xff\xe0" + b"\x00" * 40], cover_index=1),
                 # Text in eight records: a record that fails after the first must still fail the book.
                 "records.mobi": build_mobi(SAMPLE_HTML.encode("cp1252"), record_size=160),
                 "book.pdf": build_pdf(PdfTests.PAGES[:4], images=pdf_images, title="Faults")}
        for name, data in books.items():
            src = self.write(name, data)
            for option, counter in (("failwrite", "writes"), ("failread", "reads")):
                with self.subTest(f"{name} {option}"):
                    outcomes = self.fault_sweep(src, option, counter)
                    self.assertIn("WriteFailed" if option == "failwrite" else "ReadFailed", outcomes)

    def test_memory_never_changes_the_epub(self):
        # Images are kept or dropped by sizes in the file, never by the memory that happens to be
        # free: with less memory a conversion fails (NoMemory, nothing cached) or gives the same bytes.
        side = 1200
        big = zlib.compress(bytes((x * 7 + y) & 0xFF for y in range(side) for x in range(side)))
        images = {0: [("Im1", b"<< /Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceGray "
                              b"/BitsPerComponent 8 /Filter /FlateDecode" % (side, side), big)]}
        src = self.write("scan.pdf", build_pdf(PdfTests.PAGES[:2], images=images))
        reference = None
        results = set()
        for budget in (HEAP_BUDGET, 6 << 20, 4 << 20, 3 << 20, 2 << 20):
            cache = os.path.join(self.dir, f"c{budget}")
            result = convert(src, cache, budget=budget)["result"]
            results.add(result)
            epub = os.path.join(cache, "converted.epub")
            if result == "Ok":
                data = read_bytes(epub)
                reference = reference or data
                self.assertEqual(data, reference, budget)
            else:
                self.assertEqual(result, "NoMemory", budget)
                self.assertFalse(os.path.exists(epub))
                self.assertFalse(self.tagged(cache))
        self.assertEqual(results, {"Ok", "NoMemory"})
        _, _, _, imgs = check_epub(self, os.path.join(self.dir, f"c{HEAP_BUDGET}", "converted.epub"))
        self.assertEqual(len(imgs), 1)


class PdfTests(unittest.TestCase):
    PAGES = [[f"Page {p + 1} line {l + 1} says caf\u00e9 & <tags> fine." for l in range(4)] for p in range(12)]

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def write(self, name, data):
        path = os.path.join(self.dir, name)
        with open(path, "wb") as f:
            f.write(data)
        return path

    def expected(self, pages):
        return " ".join(" ".join(lines) for lines in pages).split()

    def test_text_pdf_classic_and_xref_stream(self):
        for xref_stream in (False, True):
            with self.subTest(xref_stream=xref_stream):
                src = self.write(f"doc{int(xref_stream)}.pdf",
                                 build_pdf(self.PAGES, title="PDF T\u00eftle \u2603", author="A. Author",
                                           xref_stream=xref_stream))
                cache = os.path.join(self.dir, f"cache{int(xref_stream)}")
                result = convert(src, cache)
                self.assertEqual(result["result"], "Ok")
                self.assertEqual(result["monotonic"], "1")
                meta, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
                self.assertEqual(meta["title"], "PDF T\u00eftle \u2603")
                self.assertEqual(meta["creator"], "A. Author")
                self.assertTrue(meta["identifier"].startswith("pdf-"))
                self.assertEqual(len(texts), 2, "10 pages per chapter")
                self.assertEqual(" ".join(texts).split(), self.expected(self.PAGES))

    def test_untitled_pdf_and_text_heavy_pages_split_chapters(self):
        # ~120 KB of text per page: chapters close early at the size limit, the TOC labels
        # are page ranges, and no file name leaks into the EPUB.
        line = "word " * 20
        pages = [[f"p{p}"] + [line] * 1200 for p in range(5)]
        src = self.write("heavy.pdf", build_pdf(pages))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        meta, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertFalse(meta["title"])
        self.assertGreater(len(texts), 1)
        self.assertEqual(" ".join(texts).split(), self.expected(pages))
        with zipfile.ZipFile(os.path.join(cache, "converted.epub")) as z:
            ncx = ET.fromstring(z.read("OEBPS/toc.ncx"))
            self.assertNotIn(b"heavy", z.read("OEBPS/content.opf"))
        labels = [t.text for t in ncx.iter("{http://www.daisy.org/z3986/2005/ncx/}text")][1:]
        self.assertEqual(labels[0][0], "1")
        self.assertTrue(all(re.fullmatch(r"\d+(\u2013\d+)?", label) for label in labels), labels)

    def test_crafted_pdfs_stay_bounded(self):
        font = b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>"

        def stream(body, extra=b""):
            return b"<< /Length %d%s >>\nstream\n" % (len(body), extra) + body + b"\nendstream"

        page_res = b"/Resources << /Font << /F1 6 0 R >> /XObject << /F 5 0 R >> >>"
        cases = {
            # A Form XObject that invokes itself 1000 times per run.
            "self_form.pdf": {
                3: b"<< /Type /Page /Parent 2 0 R " + page_res + b" /Contents 4 0 R >>",
                4: stream(b"BT /F1 12 Tf 72 700 Td (Hello) Tj ET /F Do"),
                5: stream(b"BT /F1 12 Tf 72 600 Td (loop) Tj ET " + b"/F Do " * 1000,
                          b" /Type /XObject /Subtype /Form /BBox [0 0 1 1] " + page_res),
                6: font,
            },
            # One text form drawn 5000 times: the page output limit stops it.
            "many_do.pdf": {
                3: b"<< /Type /Page /Parent 2 0 R " + page_res + b" /Contents 4 0 R >>",
                4: stream(b"/F Do " * 5000),
                5: stream(b"BT /F1 12 Tf 72 600 Td (" + b"x" * 5000 + b") Tj ET",
                          b" /Type /XObject /Subtype /Form /BBox [0 0 1 1] /Resources << /Font << /F1 6 0 R >> >>"),
                6: font,
            },
            # A Form XObject that inflates past the decode limit, drawn 100,000 times.
            "bomb_form.pdf": {
                3: b"<< /Type /Page /Parent 2 0 R " + page_res + b" /Contents 4 0 R >>",
                4: stream(zlib.compress(b"BT /F1 12 Tf 72 700 Td (top) Tj ET " + b"/F Do " * 100000), b" /Filter /FlateDecode"),
                5: stream(zlib.compress(b" " * (5 * 1024 * 1024)),
                          b" /Type /XObject /Subtype /Form /BBox [0 0 1 1] /Filter /FlateDecode"),
                6: font,
            },
            # A broken image drawn 100,000 times.
            "broken_image.pdf": {
                3: b"<< /Type /Page /Parent 2 0 R " + page_res + b" /Contents 4 0 R >>",
                4: stream(zlib.compress(b"BT /F1 12 Tf 72 700 Td (top) Tj ET " + b"/F Do " * 100000), b" /Filter /FlateDecode"),
                5: stream(b"\x00garbage" * 1000, b" /Type /XObject /Subtype /Image /Width 400 /Height 400 "
                          b"/ColorSpace /DeviceGray /BitsPerComponent 8 /Filter /FlateDecode"),
                6: font,
            },
            # Unterminated strings, hex strings and arrays filling the content stream.
            "unterminated.pdf": {
                3: b"<< /Type /Page /Parent 2 0 R " + page_res + b" /Contents 4 0 R >>",
                4: stream(zlib.compress(b"BT /F1 12 Tf 72 700 Td (top) Tj ET " + b"[" * 600000 + b"<" * 600000 +
                                        b"(" * 800000), b" /Filter /FlateDecode"),
                5: stream(b"BT /F1 12 Tf (form) Tj ET", b" /Type /XObject /Subtype /Form /BBox [0 0 1 1]"),
                6: font,
            },
            # A 200,000-element operand: the page keeps its other text.
            "huge_operand.pdf": {
                3: b"<< /Type /Page /Parent 2 0 R " + page_res + b" /Contents 4 0 R >>",
                4: stream(b"BT /F1 12 Tf 72 700 Td (before) Tj [" + b"(a) 1 " * 200000 + b"] TJ ET "
                          b"BT /F1 12 Tf 72 600 Td (after) Tj ET"),
                5: stream(b"BT /F1 12 Tf (form) Tj ET", b" /Type /XObject /Subtype /Form /BBox [0 0 1 1]"),
                6: font,
            },
            # A 200,000-element page entry: the page dict cannot be parsed, so the PDF has no pages.
            "huge_entry.pdf": {
                3: b"<< /Type /Page /Parent 2 0 R " + page_res + b" /Contents 4 0 R /Annots [" + b"0 " * 200000 + b"] >>",
                4: stream(b"BT /F1 12 Tf 72 700 Td (text) Tj ET"),
                5: stream(b"BT /F1 12 Tf (form) Tj ET", b" /Type /XObject /Subtype /Form /BBox [0 0 1 1]"),
                6: font,
            },
        }
        # Exact words where the page converts; None where the document must be refused.
        expected = {"self_form.pdf": ["Hello", "loop"], "many_do.pdf": None, "bomb_form.pdf": ["top"],
                    "broken_image.pdf": ["top"], "unterminated.pdf": ["top"], "huge_operand.pdf": ["before", "after"],
                    "huge_entry.pdf": None}
        for name, objs in cases.items():
            with self.subTest(name):
                objs = dict(objs)
                objs[1] = b"<< /Type /Catalog /Pages 2 0 R >>"
                objs[2] = b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>"
                src = self.write(name, assemble_pdf(objs))
                cache = os.path.join(self.dir, "cache_" + name)
                started = time.monotonic()
                result = convert(src, cache)["result"]  # a hang fails through the timeout
                self.assertLess(time.monotonic() - started, 60, "conversion took too long")
                if name == "huge_entry.pdf":
                    self.assertEqual(result, "Unsupported")
                else:
                    self.assertEqual(result, "Ok")
                    _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
                    self.assertLess(sum(len(t) for t in texts), 2 * 1024 * 1024)
                    if expected[name] is not None:
                        self.assertEqual(" ".join(texts).split(), expected[name])
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub.tmp")))

        # A page tree 100 levels deep next to a normal page: the deep page is dropped.
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 3: b"<< /Type /Page /Parent 2 0 R /Resources << /Font "
                b"<< /F1 6 0 R >> >> /Contents 4 0 R >>", 4: stream(b"BT /F1 12 Tf 72 700 Td (top) Tj ET"), 6: font}
        kids = 7
        objs[2] = b"<< /Type /Pages /Kids [3 0 R %d 0 R] /Count 2 >>" % kids
        for level in range(100):
            objs[kids + level] = b"<< /Type /Pages /Kids [%d 0 R] /Count 1 >>" % (kids + level + 1)
        objs[kids + 100] = b"<< /Type /Page /Resources << /Font << /F1 6 0 R >> >> /Contents 4 0 R >>"
        src = self.write("deep.pdf", assemble_pdf(objs))
        cache = os.path.join(self.dir, "cache_deep")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertEqual(" ".join(texts).split(), ["top"])

    def test_images_gray_flate_and_jpeg_passthrough(self):
        gray = bytes(range(0, 256, 16))  # 4x4, 8 bpc
        jpeg = b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00\xff\xd9"
        images = {0: [("Im1", b"<< /Type /XObject /Subtype /Image /Width 4 /Height 4 /ColorSpace /DeviceGray "
                                b"/BitsPerComponent 8 /Filter /FlateDecode", zlib.compress(gray)),
                      ("Im2", b"<< /Type /XObject /Subtype /Image /Width 1 /Height 1 /ColorSpace /DeviceRGB "
                                b"/BitsPerComponent 8 /Filter /DCTDecode", jpeg)]}
        src = self.write("img.pdf", build_pdf(self.PAGES[:2], images=images))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        _, texts, names, imgs = check_epub(self, os.path.join(cache, "converted.epub"))
        pngs = [n for n in imgs if n.endswith(".png")]
        jpgs = [n for n in imgs if n.endswith(".jpg")]
        self.assertEqual(len(pngs), 1)
        self.assertEqual(imgs[jpgs[0]], jpeg)
        width, height, color, _, pixels = parse_png(imgs[pngs[0]])
        self.assertEqual((width, height, color), (4, 4, 0))
        self.assertEqual(pixels, gray)

    def test_cmyk_jpeg_left_out_and_text_kept(self):
        def jpeg(components):  # SOI, APP0, SOF0 (8x8, 8-bit), EOI: the converter reads headers only
            sof = b"\x08\x00\x08\x00\x08" + bytes([components]) + b"".join(
                bytes([i + 1, 0x11, 0]) for i in range(components))
            return (b"\xff\xd8\xff\xe0\x00\x10JFIF\x00\x01\x01\x00\x00\x01\x00\x01\x00\x00"
                    b"\xff\xc0" + struct.pack(">H", 2 + len(sof)) + sof + b"\xff\xd9")
        ycc, cmyk = jpeg(3), jpeg(4)
        images = {0: [("Im1", b"<< /Type /XObject /Subtype /Image /Width 8 /Height 8 /ColorSpace /DeviceRGB "
                                b"/BitsPerComponent 8 /Filter /DCTDecode", ycc),
                      ("Im2", b"<< /Type /XObject /Subtype /Image /Width 8 /Height 8 /ColorSpace /DeviceCMYK "
                                b"/BitsPerComponent 8 /Filter /DCTDecode /Decode [1 0 1 0 1 0 1 0]", cmyk)],
                  1: [("Im3", b"<< /Type /XObject /Subtype /Image /Width 8 /Height 8 /ColorSpace /DeviceCMYK "
                                b"/BitsPerComponent 8 /Filter /DCTDecode", cmyk)]}
        src = self.write("cmyk.pdf", build_pdf(self.PAGES[:2], images=images))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        _, texts, _, imgs = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertEqual(list(imgs.values()), [ycc])
        self.assertEqual(" ".join(texts).split(), " ".join(sum(self.PAGES[:2], [])).split())

    def test_jpeg_frame_headers_follow_the_readers_rule(self):
        # The reader's rule (lib/JpegFrame): the LAST frame header counts, only 1 or 3 components pass, and a frame
        # header cut short or a walk that JPEGDEC could read differently is left out. No frame header passes.
        def seg(marker, payload):
            return b"\xff" + bytes([marker]) + struct.pack(">H", 2 + len(payload)) + payload

        def sof(components, marker=0xC0):
            return seg(marker, b"\x08\x00\x08\x00\x08" + bytes([components]) + b"".join(
                bytes([i + 1, 0x11, 0]) for i in range(components)))
        soi, sos, eoi = b"\xff\xd8", seg(0xDA, b"\x01\x01\x00\x00\x3f\x00"), b"\xff\xd9"
        kept = {"gray": soi + sof(1) + sos, "ycc": soi + sof(3) + sos, "cmyk_then_ycc": soi + sof(4) + sof(3) + sos,
                "app1_hides_cmyk": soi + seg(0xE1, b"Exif\x00\x00" + sof(4)) + sof(3) + sos,
                "no_frame": soi + seg(0xE0, b"JFIF\x00") + eoi, "sof2_ycc": soi + sof(3, 0xC2) + sos}
        left_out = {"ycc_then_cmyk": soi + sof(3) + sof(4) + sos, "nf0": soi + sof(0) + sos, "nf2": soi + sof(2) + sos,
                    "nf33": soi + sof(33) + sos, "nf255": soi + sof(255) + sos, "cut_short": soi + sof(4)[:7],
                    "sof5_cmyk": soi + sof(3) + sof(4, 0xC5) + sos,
                    "len_8_nf4": soi + b"\xff\xc0\x00\x08\x08\x00\x08\x00\x08\x04" + sos,
                    "stray_byte": soi + b"\x00" + sof(4) + sos, "after_eoi": soi + sof(3) + eoi + sof(33) + sos}
        dct = b"<< /Type /XObject /Subtype /Image /Width 8 /Height 8 /ColorSpace /DeviceRGB /BitsPerComponent 8 " \
              b"/Filter /DCTDecode"
        every = list(kept.items()) + list(left_out.items())
        images = {0: [(f"Im{i}", dct, data) for i, (_, data) in enumerate(every)]}
        src = self.write("frames.pdf", build_pdf(self.PAGES[:1], images=images))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        _, texts, _, imgs = check_epub(self, os.path.join(cache, "converted.epub"))
        stored = [name for name, data in every if data in imgs.values()]
        self.assertEqual(stored, list(kept))
        self.assertEqual(" ".join(texts).split(), " ".join(self.PAGES[0]).split())

    def test_left_out_images_never_stop_later_ones(self):
        # More unsupported JPEGs than the converter remembers (64), then a supported JPEG and a gray image: both
        # must still be stored, and every left-out image counted.
        def jpeg(components):
            sof = b"\x08\x00\x08\x00\x08" + bytes([components]) + b"".join(
                bytes([i + 1, 0x11, 0]) for i in range(components))
            return b"\xff\xd8\xff\xc0" + struct.pack(">H", 2 + len(sof)) + sof + b"\xff\xd9"
        dct = b"<< /Type /XObject /Subtype /Image /Width 8 /Height 8 /ColorSpace /Device%s /BitsPerComponent 8%s"
        ycc, gray = jpeg(3), bytes(64)
        images = {0: [(f"C{i}", dct % (b"CMYK", b" /Filter /DCTDecode"), jpeg(4)) for i in range(70)],
                  1: [("R", dct % (b"RGB", b" /Filter /DCTDecode"), ycc), ("G", dct % (b"Gray", b""), gray)]}
        src = self.write("many.pdf", build_pdf(self.PAGES[:2], images=images))
        cache = os.path.join(self.dir, "cache")
        epub = os.path.join(cache, "converted.epub")
        proc = subprocess.run([HARNESS, "convert", src, cache, epub], capture_output=True, timeout=120,
                              env=dict(ENV, BOOKCONV_LOG="1"))
        self.assertEqual(proc.returncode, 0, proc.stderr.decode(errors="replace")[-2000:])
        _, _, _, imgs = check_epub(self, epub)
        self.assertEqual(sorted(n.rsplit(".", 1)[1] for n in imgs), ["jpg", "png"])
        self.assertIn(ycc, imgs.values())
        self.assertIn("2 images, 70 left out", proc.stderr.decode(errors="replace"))

    def test_image_only_pdf_converts(self):
        gray = bytes(16)
        images = {0: [("Im1", b"<< /Type /XObject /Subtype /Image /Width 4 /Height 4 /ColorSpace /DeviceGray "
                                b"/BitsPerComponent 8", gray)]}
        src = self.write("scan.pdf", build_pdf([[]], images=images))
        cache = os.path.join(self.dir, "cache")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        _, _, names, imgs = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertEqual(len(imgs), 1)

    def test_refusals(self):
        valid = build_pdf(self.PAGES[:3])
        cases = {
            "encrypted.pdf": (build_pdf(self.PAGES[:1], encrypt=True), "Drm"),
            "empty_pages.pdf": (build_pdf([[]]), "Unsupported"),
            "notpdf.pdf": (b"hello world " * 20, "Unsupported"),
            "trunc_head.pdf": (valid[:40], "Unsupported"),
            "trunc_half.pdf": (valid[:len(valid) // 2], "Unsupported"),
            "no_startxref.pdf": (valid.replace(b"startxref", b"startxrex"), "Unsupported"),
            "startxref_past_end.pdf": (re.sub(rb"startxref\n\d+", b"startxref\n999999999", valid), "Unsupported"),
        }
        for name, (data, expected) in cases.items():
            with self.subTest(name):
                src = self.write(name, data)
                cache = os.path.join(self.dir, "cache_" + name)
                result = convert(src, cache)["result"]
                if expected is not None:
                    self.assertEqual(result, expected)
                if result != "Ok":
                    self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub")))
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub.tmp")))

    def test_page_tree_cycle_and_shared_nodes(self):
        # The root lists itself and the page twice: the page converts once.
        font = b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Kids [3 0 R 2 0 R 3 0 R] /Count 2 >>",
                3: b"<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
                4: pdf_stream(b"BT /F1 12 Tf 72 700 Td (only once) Tj ET"), 5: font}
        src = self.write("cycle.pdf", assemble_pdf(objs))
        cache = os.path.join(self.dir, "cache_cycle")
        self.assertEqual(convert(src, cache)["result"], "Ok")
        _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertEqual(" ".join(texts).split(), ["only", "once"])

    def test_cancel_and_disk_full_leave_no_epub(self):
        src = self.write("long.pdf", build_pdf(self.PAGES * 3))
        for option, expected in (("cancel=40", "Cancelled"), ("diskfull=5000", "WriteFailed")):
            with self.subTest(option):
                cache = os.path.join(self.dir, "cache_" + option.split("=")[0])
                self.assertEqual(convert(src, cache, option)["result"], expected)
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub")))
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub.tmp")))
                self.assertEqual(convert(src, cache)["result"], "Ok")

    def convert_words(self, name, data):
        src = self.write(name, data)
        cache = os.path.join(self.dir, "cache_" + name)
        result = convert(src, cache)
        self.assertEqual(result["result"], "Ok")
        _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        return " ".join(texts).split()

    def text_page_objects(self, lines):
        content = b"BT /F1 12 Tf 72 720 Td 14 TL\n" + b"".join(pdf_string(l) + b" Tj T*\n" for l in lines) + b"ET\n"
        data = zlib.compress(content)
        return {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                3: b"<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
                4: pdf_stream(data, b" /Filter /FlateDecode"),
                5: b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /Encoding /WinAnsiEncoding >>"}

    def test_object_streams_and_xref_stream_predictors(self):
        # Catalog, page tree, page and font live in a compressed object stream, reached through
        # type-2 rows of an xref stream; the rows themselves are PNG Up-predicted.
        lines = ["Objects from a stream", "decode fine"]
        for xref in ("stream", "predictor"):
            with self.subTest(xref):
                data = write_pdf(self.text_page_objects(lines), xref=xref, objstm={1, 2, 3, 5})
                self.assertEqual(self.convert_words(f"objstm_{xref}.pdf", data), " ".join(lines).split())

    def test_type0_font_with_tounicode_cmap(self):
        # Two-byte codes through bfchar, bfrange with an incrementing destination, bfrange with an
        # array (a ligature among them), a duplicate definition (the first wins) and an unmapped code.
        cmap = (b"/CIDInit /ProcSet findresource begin 12 dict begin begincmap\n"
                b"1 begincodespacerange <0000> <FFFF> endcodespacerange\n"
                b"3 beginbfchar <0003> <0048> <0004> <0069> <0003> <0058> endbfchar\n"
                b"2 beginbfrange <0010> <0019> <0030> <0020> <0022> [<00660069> <0041> <00E9>] endbfrange\n"
                b"endcmap CMapName currentdict /CMap defineresource pop end end\n")
        font = (b"<< /Type /Font /Subtype /Type0 /BaseFont /X /Encoding /Identity-H "
                b"/DescendantFonts [7 0 R] /ToUnicode 6 0 R >>")
        content = (b"BT /F1 12 Tf 72 700 Td <00030004> Tj 0 -20 Td <0011001200130019> Tj 0 -20 Td "
                   b"<002000040021> Tj 0 -20 Td <00220005> Tj ET")
        data = one_page_pdf(content, font=font, extra=[pdf_stream(zlib.compress(cmap), b" /Filter /FlateDecode"),
                                                        b"<< /Type /Font /Subtype /CIDFontType2 /BaseFont /X >>"])
        self.assertEqual(self.convert_words("type0.pdf", data), ["Hi", "1239", "fiiA", "\u00e9\ufffd"])

    def test_differences_encoding(self):
        font = (b"<< /Type /Font /Subtype /Type1 /BaseFont /Times-Roman /Encoding << /BaseEncoding /WinAnsiEncoding "
                b"/Differences [65 /eacute /germandbls 90 /uni263A /fi] >> >>")
        data = one_page_pdf(b"BT /F1 12 Tf 72 700 Td (ABCZ[ \x93q\x94) Tj ET", font=font)
        self.assertEqual(self.convert_words("diff.pdf", data), ["\u00e9\u00dfC\u263a\ufb01", "\u201cq\u201d"])

    def test_incremental_update_uses_the_newest_revision(self):
        base = write_pdf(self.text_page_objects(["old revision text"]))
        newer = zlib.compress(b"BT /F1 12 Tf 72 720 Td (new revision text) Tj ET")
        for xref in ("classic", "stream"):
            with self.subTest(xref):
                data = write_pdf({4: pdf_stream(newer, b" /Filter /FlateDecode")}, base=base, xref=xref)
                self.assertEqual(self.convert_words(f"update_{xref}.pdf", data), ["new", "revision", "text"])

    def test_text_drawn_through_forms(self):
        form = pdf_stream(b"BT /F1 12 Tf 72 600 Td (inside the form) Tj ET",
                          b" /Type /XObject /Subtype /Form /BBox [0 0 600 800] /Resources << /Font << /F1 5 0 R >> >>")
        data = one_page_pdf(b"BT /F1 12 Tf 72 700 Td (page text) Tj ET q /Fm1 Do Q", extra=[form],
                            resources=b"/XObject << /Fm1 6 0 R >>")
        self.assertEqual(self.convert_words("form.pdf", data), ["page", "text", "inside", "the", "form"])

    def test_fuzzed_pdf_never_crashes(self):
        gray = bytes(range(0, 256, 16))
        images = {1: [("Im1", b"<< /Type /XObject /Subtype /Image /Width 4 /Height 4 /ColorSpace /DeviceGray "
                                b"/BitsPerComponent 8 /Filter /FlateDecode", zlib.compress(gray))]}
        seeds = [build_pdf(self.PAGES[:3], title="Fuzz", images=images, xref_stream=xref_stream)
                 for xref_stream in (False, True)]
        seeds.append(write_pdf(self.text_page_objects(["Object stream seed", "two lines"]), xref="predictor",
                               objstm={1, 2, 3, 5}))
        for i, seed in enumerate(seeds):
            src = self.write(f"seed{i}.pdf", seed)
            work = os.path.join(self.dir, f"fuzz{i}")
            os.mkdir(work)
            out = run("fuzz", src, work, 1000, 99 + i, timeout=900).decode()
            self.assertTrue(out.startswith("fuzz-done"), out)
            print(out.strip(), file=sys.stderr)
            check_fuzz_outputs(self, work)


class HostileInputTests(unittest.TestCase):
    """Small files that ask for unbounded memory or time. Each must convert or be refused within
    the device-like heap (an unchecked allocation past it aborts the harness), quickly, and with
    progress reported often enough for the watchdog and the Back key."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def run_book(self, name, data, *options, expected="Ok", seconds=30, **kw):
        path = os.path.join(self.dir, name)
        with open(path, "wb") as f:
            f.write(data)
        cache = os.path.join(self.dir, "cache_" + name)
        started = time.monotonic()
        result = convert(path, cache, *options, timeout=300, **kw)
        self.assertLess(time.monotonic() - started, seconds, f"{name} took too long")
        if expected is not None:
            self.assertEqual(result["result"], expected, name)
        return result, os.path.join(cache, "converted.epub")

    def chapters(self, epub):
        with zipfile.ZipFile(epub) as z:
            return {n: len(z.read(n)) for n in z.namelist() if n.endswith(".xhtml")}

    def test_mobi_chapters_split_whatever_the_markup(self):
        # Entities, void tags and images never reach the text path's split check: the chapter
        # buffer must still split at the hard limit (320 KB plus 16 KB slack).
        for name, body in (("amp.mobi", b"<p>" + b"&amp;" * 600000), ("br.mobi", b"<p>" + b"<br>" * 800000)):
            with self.subTest(name):
                result, epub = self.run_book(name, text_book(body))
                sizes = self.chapters(epub)
                self.assertGreater(len(sizes), 5)
                self.assertLess(max(sizes.values()), 340 * 1024)

    def test_mobi_image_records_are_bounded(self):
        # 60,000 distinct image records: at most 2000 images are stored.
        n = 60000
        body = b"<p>" + b"".join(b'<img recindex="%d">' % i for i in range(1, n + 1))
        result, epub = self.run_book("many_images.mobi", text_book(body, images=[b"\xff\xd8\xff\xe0"] * n), seconds=120)
        with zipfile.ZipFile(epub) as z:
            self.assertEqual(sum(1 for name in z.namelist() if name.startswith("OEBPS/images/")), 2000)

    def test_mobi_missing_image_is_read_once(self):
        # 8000 references to one 1 MB record that is not an image: its signature is read, once, and
        # never the record. (The fingerprint reads 32 KB windows of the file in 1024 calls of 256
        # bytes, 256 KB in all.)
        body = b"<p>" + b'<img recindex="1">' * 8000
        result, _ = self.run_book("img_miss.mobi", text_book(body, images=[b"\0" * (1000 * 1024)]))
        self.assertLess(int(result["reads"]), 1024 + 100)
        self.assertLess(int(result["read_bytes"]), 256 * 1024 + len(body) + 64 * 1024)

    def test_mobi_images_report_progress(self):
        # A comic: one short page of text referencing 300 image records of 100 KB. The images are
        # 30 MB of reads with no text between them; progress must still come every few hundred KB
        # (the watchdog, the Back key), and each record is read once.
        body = b"<p>" + b"".join(b'<img recindex="%d">' % i for i in range(1, 301)) + b"</p>"
        images = [b"\xff\xd8\xff\xe0" + bytes([i % 256]) * (100 * 1024) for i in range(300)]
        result, epub = self.run_book("comic.mobi", text_book(body, images=images))
        self.assertGreater(int(result["progress_calls"]), 100)
        self.assertLess(int(result["read_bytes"]), 300 * 101 * 1024 + 512 * 1024)

    def test_mobi_thousands_of_chapters(self):
        # 9990 page-break chapters with headings of 60 escaped '&': the package files (content.opf,
        # toc.ncx) and the per-chapter lists pass a megabyte each. They must fit, or the conversion
        # must fail with NoMemory, at every heap size: never abort.
        body = b"".join(b"<h1>" + b"&amp;" * 60 + b"</h1><p>" + b"x" * 130 + b"</p><mbp:pagebreak/>"
                        for _ in range(9990))
        data = text_book(body)
        result, epub = self.run_book("chapters.mobi", data, seconds=60)
        self.assertEqual(len(self.chapters(epub)), 9990)
        with zipfile.ZipFile(epub) as z:
            ncx = z.read("OEBPS/toc.ncx")
        self.assertEqual(ncx.count(b"&amp;" * 60), 9990)
        self.assertGreater(int(result["progress_calls"]), 9990 // 16, "progress every 16 chapters")
        # Below the budget the conversion fails with NoMemory or writes the same bytes.
        reference = read_bytes(epub)
        outcomes = set()
        for budget in range(1200 << 10, MOBI_HEAP_BUDGET, 48 << 10):
            with self.subTest(budget=budget):
                low, low_epub = self.run_book(f"chapters_low_{budget}.mobi", data, expected=None, budget=budget,
                                              seconds=60)
                outcomes.add(low["result"])
                if low["result"] == "Ok":
                    self.assertEqual(read_bytes(low_epub), reference)
                else:
                    self.assertEqual(low["result"], "NoMemory")
        self.assertEqual(outcomes, {"Ok", "NoMemory"})
        # Just below the smallest heap that converts, a kilobyte at a time: one more chapter title
        # or ZIP entry block that does not fit must fail the conversion, not drop the entry.
        lo, hi = 1200 << 10, MOBI_HEAP_BUDGET
        while hi - lo > 1024:
            mid = (lo + hi) // 2
            ok = self.run_book(f"chapters_min_{mid}.mobi", data, expected=None, budget=mid, seconds=60)[0]
            lo, hi = (lo, mid) if ok["result"] == "Ok" else (mid, hi)
        for budget in range(hi - (48 << 10), hi, 1024):
            with self.subTest(budget=budget):
                low, low_epub = self.run_book(f"chapters_fine_{budget}.mobi", data, expected=None, budget=budget,
                                              seconds=60)
                if low["result"] == "Ok":
                    self.assertEqual(read_bytes(low_epub), reference)
                else:
                    self.assertEqual(low["result"], "NoMemory")
        # The lists grow in steps, so an unchecked one aborts only in narrow windows of heap size.
        for budget in range(6 << 20, (7 << 20) + 1, 32 << 10):
            with self.subTest(budget=budget):
                self.assertIn(self.run_book(f"chapters_{budget}.mobi", data, expected=None, budget=budget,
                                            seconds=60)[0]["result"], ("Ok", "NoMemory"))

    def test_mobi_cover_offset_at_int32_max(self):
        exth = b"EXTH" + struct.pack(">II", 24, 1) + struct.pack(">III", 201, 12, 0x7FFFFFFF)
        recs = [raw_record0(1, 9, 1, exth=exth), b"<p>hi</p>"]
        self.run_book("cover_ovf.mobi", pdb_book(recs))  # UBSan aborts on signed overflow

    def test_huff_record_cannot_expand_past_a_record(self):
        # One 25-byte HUFF record whose nested phrases expand to 4 MB: a text record never holds more
        # than 64 KB, so only that much is decoded, and the decoder never runs long between reports.
        huff = bytearray(24 + 1024 + 256)
        huff[0:4] = b"HUFF"
        struct.pack_into(">II", huff, 8, 24, 24 + 1024)
        for b in range(256):  # every code is 8 bits, terminal, phrase index = the byte
            struct.pack_into(">I", huff, 24 + 4 * b, ((2 * b) << 8) | 0x80 | 8)
        phrases = [struct.pack(">H", 0x8000), struct.pack(">H", 0x8001) + b"a",
                   struct.pack(">H", 60) + bytes([0]) * 59 + bytes([1])] + \
            [struct.pack(">H", 64) + bytes([k]) * 64 for k in (2, 3, 4)]
        index, body = bytearray(), bytearray()
        for ph in phrases:
            index += struct.pack(">H", 2 * len(phrases) + len(body))
            body += ph
        cdic = b"CDIC" + struct.pack(">III", 16, len(phrases), 8) + bytes(index + body)
        raw_len = 4 * 1024 * 1024
        recs = [raw_record0(17480, raw_len, 1, huff_rec=2, huff_count=2), bytes([5]) * 25, bytes(huff), cdic]
        result, epub = self.run_book("huff_bomb.mobi", pdb_book(recs))
        self.assertLess(sum(self.chapters(epub).values()), 80 * 1024)

    def test_pdf_single_show_is_capped(self):
        # One Tj of 256 KB of '&' (the most one string may hold) would escape to 1.25 MB; the page
        # stops at its 1 MB output limit.
        result, epub = self.run_book("amp_tj.pdf", one_page_pdf(b"BT /F1 12 Tf (" + b"&" * (256 * 1024 - 16) +
                                                                    b") Tj ET"))
        self.assertLess(max(self.chapters(epub).values()), 1100 * 1024)

    def test_pdf_cmap_amplification_is_capped(self):
        # Each one-byte code maps to 8 UTF-16 units: a 256 KB string would decode to 6 MB.
        cmap = (b"1 begincodespacerange <00> <FF> endcodespacerange 1 beginbfrange <00> <FF> <" +
                b"00410042004300440045004600470048" + b"> endbfrange")
        font = b"<< /Type /Font /Subtype /Type1 /BaseFont /X /ToUnicode 6 0 R >>"
        data = one_page_pdf(b"BT /F1 12 Tf (" + b"a" * (256 * 1024 - 16) + b") Tj ET", font=font, extra=[pdf_stream(cmap)])
        result, epub = self.run_book("cmap_amp.pdf", data)
        self.assertLess(max(self.chapters(epub).values()), 1100 * 1024)

    def test_pdf_inline_fonts_are_bounded(self):
        # A direct (uncached) Type0 font dict with a 65,536-entry CMap, selected by 200 Tf operators.
        cmap = b"beginbfchar\n" + b"".join(b"<%04X><0041>\n" % i for i in range(65536)) + b"endbfchar\n"
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                3: b"<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 << /Type /Font /Subtype /Type0 "
                   b"/ToUnicode 5 0 R >> >> >> /Contents 4 0 R >>",
                4: pdf_stream(b"BT " + b"/F1 1 Tf <0041> Tj " * 200 + b"ET"),
                5: pdf_stream(zlib.compress(cmap), b" /Filter /FlateDecode")}
        self.run_book("inline_font.pdf", write_pdf(objs), seconds=60)

    def test_pdf_large_fonts_across_pages_are_bounded(self):
        # 40 pages, each with its own full two-byte CMap font (about 1.3 MB of map each).
        cmap = zlib.compress(b"beginbfchar\n" + b"".join(b"<%04X><%04X>\n" % (i, 0x4E00 + i % 20000)
                                                         for i in range(65536)) + b"endbfchar\n")
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 3: pdf_stream(cmap, b" /Filter /FlateDecode")}
        kids = []
        for p in range(40):
            page, content, font = 10 + 3 * p, 11 + 3 * p, 12 + 3 * p
            objs[page] = b"<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 %d 0 R >> >> /Contents %d 0 R >>" % (
                font, content)
            objs[content] = pdf_stream(b"BT /F1 12 Tf 72 700 Td <0001 0002> Tj ET")
            objs[font] = b"<< /Type /Font /Subtype /Type0 /BaseFont /F%d /ToUnicode 3 0 R >>" % p
            kids.append(b"%d 0 R" % page)
        objs[2] = b"<< /Type /Pages /Kids [" + b" ".join(kids) + b"] /Count 40 >>"
        self.run_book("many_fonts.pdf", write_pdf(objs), seconds=120)

    def test_pdf_tounicode_resync_is_linear(self):
        # A ToUnicode stream of a million '(' (just under its 1 MB cap): each failed string parse
        # used to rescan to the end, about 40 minutes on the host.
        font = b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica /ToUnicode 6 0 R >>"
        cmap = pdf_stream(zlib.compress(b"(" * (1024 * 1024 - 64)), b" /Filter /FlateDecode")
        self.run_book("paren_cmap.pdf", one_page_pdf(b"BT /F1 12 Tf (a) Tj ET", font=font, extra=[cmap]))

    def test_pdf_cmap_lookup_is_logarithmic(self):
        # 40,960 CMap entries; four pages of 150,000 shows each hit the entry defined last, which a
        # linear scan reaches after every other one: 2.5e10 compares.
        cmap = b"beginbfchar\n" + b"".join(b"<%04X><0041>\n" % (2 * i) for i in range(32768)) + b"endbfchar\n"
        cmap += b"beginbfrange\n" + b"".join(b"<%04X><%04X><0042>\n" % (0x8001 + 4 * i, 0x8001 + 4 * i)
                                              for i in range(8192)) + b"endbfrange\n"
        font = b"<< /Type /Font /Subtype /Type0 /BaseFont /X /ToUnicode 6 0 R >>"
        content = zlib.compress(b"BT /F1 12 Tf " + b"<FFFD> Tj " * 150000 + b"ET")
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>",
                2: b"<< /Type /Pages /Kids [3 0 R 7 0 R 8 0 R 9 0 R] /Count 4 >>",
                4: pdf_stream(content, b" /Filter /FlateDecode"), 5: font,
                6: pdf_stream(zlib.compress(cmap), b" /Filter /FlateDecode")}
        for page in (3, 7, 8, 9):
            objs[page] = b"<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>"
        result, epub = self.run_book("cmap_scan.pdf", write_pdf(objs), seconds=10)
        with zipfile.ZipFile(epub) as z:
            text = b"".join(z.read(n) for n in z.namelist() if n.endswith(".xhtml"))
        self.assertEqual(text.count(b"B"), 4 * 150000)

    def test_pdf_decode_budget_never_wraps(self):
        # Eight forms use up the page's 16 MB decode budget less a few bytes; a small form that
        # finishes decoding in one step then overshoots it. 4000 more big forms must all be refused.
        big = pdf_stream(zlib.compress(b"%" + b"a" * (2 * 1024 * 1024 - 300)),
                         b" /Type /XObject /Subtype /Form /BBox [0 0 1 1] /Filter /FlateDecode")
        small = pdf_stream(zlib.compress(b"%" + b"b" * 10000),
                           b" /Type /XObject /Subtype /Form /BBox [0 0 1 1] /Filter /FlateDecode")
        content = b"BT /F1 12 Tf 72 700 Td (top) Tj ET " + b"/Fa Do\n" * 8 + b"/Fb Do\n" + b"/Fa Do\n" * 4000
        data = one_page_pdf(content, extra=[big, small], resources=b"/XObject << /Fa 6 0 R /Fb 7 0 R >>")
        self.run_book("form_budget.pdf", data, seconds=10)

    def test_pdf_open_reports_progress(self):
        # A page tree of 20,000 empty /Pages nodes listed in descending order: opening walks all of
        # them, and must report progress (the watchdog, the Back key) while it does.
        n, groups = 19992, 4
        per = n // groups
        first = 3 + groups
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>",
                2: b"<< /Type /Pages /Kids [" + b" ".join(b"%d 0 R" % (3 + g) for g in reversed(range(groups))) +
                   b"] /Count 0 >>"}
        for g in range(groups):
            lo = first + g * per
            objs[3 + g] = b"<< /Type /Pages /Kids [" + b" ".join(b"%d 0 R" % i for i in range(lo + per - 1, lo - 1, -1)) + \
                b"] /Count 0 >>"
        for i in range(first, first + n):
            objs[i] = b"<< /Type /Pages /Kids [] /Count 0 >>"
        result, _ = self.run_book("open.pdf", assemble_pdf(objs), expected="Unsupported", seconds=60)
        self.assertGreater(int(result["progress_calls"]), 100)
        # Back during the walk cancels it.
        result, _ = self.run_book("open_cancel.pdf", assemble_pdf(objs), "cancel=0", expected="Cancelled")

    def test_pdf_large_gray_scan_image(self):
        # A 1448 x 1448 grayscale page (2 MB raw) re-encodes to PNG within the heap.
        side = 1448
        img = pdf_stream(zlib.compress(b"\x80" * (side * side)),
                         b" /Type /XObject /Subtype /Image /Width %d /Height %d /ColorSpace /DeviceGray "
                         b"/BitsPerComponent 8 /Filter /FlateDecode" % (side, side))
        data = one_page_pdf(b"q 100 0 0 100 0 0 cm /Im1 Do Q", extra=[img], resources=b"/XObject << /Im1 6 0 R >>")
        result, epub = self.run_book("big_gray.pdf", data)
        with zipfile.ZipFile(epub) as z:
            pngs = [n for n in z.namelist() if n.endswith(".png")]
            self.assertEqual(len(pngs), 1)
            width, height, _, _, pixels = parse_png(z.read(pngs[0]))
        self.assertEqual((width, height), (side, side))
        self.assertEqual(pixels, b"\x80" * (side * side))

    def test_pdf_image_over_the_cap_is_dropped_on_every_device(self):
        # 2000 x 2000 RGB (12 MB of samples) is over the 3 MB cap whatever memory is free.
        img = pdf_stream(zlib.compress(b"\x10" * (2000 * 2000 * 3)),
                         b" /Type /XObject /Subtype /Image /Width 2000 /Height 2000 /ColorSpace /DeviceRGB "
                         b"/BitsPerComponent 8 /Filter /FlateDecode")
        data = one_page_pdf(b"BT /F1 12 Tf 72 700 Td (caption) Tj ET /Im1 Do", extra=[img],
                            resources=b"/XObject << /Im1 6 0 R >>")
        for budget in (HEAP_BUDGET, 64 << 20):
            with self.subTest(budget=budget):
                result, epub = self.run_book(f"huge_rgb_{budget}.pdf", data, budget=budget)
                with zipfile.ZipFile(epub) as z:
                    self.assertFalse([n for n in z.namelist() if n.startswith("OEBPS/images/")])

    def text_of(self, epub):
        with zipfile.ZipFile(epub) as z:
            markup = b"".join(z.read(n) for n in sorted(z.namelist()) if n.endswith(".xhtml")).decode()
        return html.unescape(re.sub(r"<[^>]+>", "", re.sub(r"<head>.*?</head>", "", markup, flags=re.S)))

    def test_pdf_fonts_stay_cached_across_pages(self):
        # 40 pages share four fonts whose ToUnicode maps hold 20,000 codes each (1.7 MB of maps,
        # under the cache budget): each map is read and parsed once, not once per page.
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>"}
        fonts = b""
        rng = random.Random(7)
        for k in range(4):
            cmap = b"beginbfchar\n" + b"".join(b"<%04X><%04X>\n" % (j, 0x4E00 + rng.randrange(20000))
                                               for j in range(1, 20001)) + b"endbfchar\n"
            objs[3 + 2 * k] = pdf_stream(zlib.compress(cmap), b" /Filter /FlateDecode")
            objs[4 + 2 * k] = b"<< /Type /Font /Subtype /Type0 /BaseFont /F%d /ToUnicode %d 0 R >>" % (k, 3 + 2 * k)
            fonts += b"/F%d %d 0 R " % (k, 4 + 2 * k)
        kids = []
        for p in range(40):
            content = b"BT " + b"".join(b"/F%d 11 Tf 72 %d Td <0001 0002> Tj " % (k, 700 - 20 * k) for k in range(4))
            objs[100 + 2 * p] = (b"<< /Type /Page /Parent 2 0 R /Resources << /Font << " + fonts +
                                 b">> >> /Contents %d 0 R >>" % (101 + 2 * p))
            objs[101 + 2 * p] = pdf_stream(content + b"ET")
            kids.append(b"%d 0 R" % (100 + 2 * p))
        objs[2] = b"<< /Type /Pages /Kids [" + b" ".join(kids) + b"] /Count 40 >>"
        data = write_pdf(objs)
        result, epub = self.run_book("cjk_pages.pdf", data)
        self.assertLess(int(result["read_bytes"]), 4 * len(data))  # 40 times the maps: 16 MB

    def test_pdf_fonts_of_one_page_are_bounded(self):
        # One page selects 30 fonts whose maps hold 20,000 codes each (about 12 MB together). Fonts
        # past the cache budget are refused for that page, and their text falls back to Latin-1,
        # rather than the conversion running out of memory.
        cmap = b"beginbfchar\n" + b"".join(b"<%04X><%04X>\n" % (j, 0x4E00 + j % 20000) for j in range(1, 20001)) + \
            b"endbfchar\n"
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                5: pdf_stream(zlib.compress(cmap), b" /Filter /FlateDecode")}
        fonts, content = b"", b"BT "
        for k in range(30):
            objs[10 + k] = b"<< /Type /Font /Subtype /Type0 /BaseFont /F%d /ToUnicode 5 0 R >>" % k
            fonts += b"/F%d %d 0 R " % (k, 10 + k)
            content += b"/F%d 11 Tf 72 %d Td <0001> Tj " % (k, 700 - 20 * k)
        objs[3] = b"<< /Type /Page /Parent 2 0 R /Resources << /Font << " + fonts + b">> >> /Contents 4 0 R >>"
        objs[4] = pdf_stream(content + b"ET")
        result, epub = self.run_book("thirty_fonts.pdf", write_pdf(objs))
        self.assertIn("\u4e01", self.text_of(epub))

    def test_pdf_inline_font_is_built_once(self):
        # A direct font dict (MacRoman with a ToUnicode map) selected by 120 Tf on one page: built
        # once and reused, so every line decodes through the map; none falls back to Latin-1.
        cmap = b"1 begincodespacerange <00> <FF> endcodespacerange 1 beginbfrange <20> <7E> <0020> endbfrange"
        font = (b"<< /Type /Font /Subtype /Type1 /BaseFont /X /Encoding /MacRomanEncoding /ToUnicode 5 0 R >>")
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                3: b"<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 " + font + b" >> >> /Contents 4 0 R >>",
                4: pdf_stream(b"BT " + b"".join(b"/F1 12 Tf 0 -14 Td (line%03d caf\x8e) Tj " % i for i in range(120)) +
                              b"ET"),
                5: pdf_stream(cmap)}
        result, epub = self.run_book("inline_font120.pdf", write_pdf(objs))
        self.assertEqual(self.text_of(epub).count("caf\u00e9"), 120)
        # Two different direct dicts are two fonts.
        other = font.replace(b"/MacRomanEncoding", b"/WinAnsiEncoding")
        objs[3] = (b"<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 " + font + b" /F2 " + other +
                   b" >> >> /Contents 4 0 R >>")
        objs[4] = pdf_stream(b"BT /F1 12 Tf (a\x8e) Tj /F2 12 Tf 0 -14 Td (b\xe9) Tj ET")
        result, epub = self.run_book("inline_fonts2.pdf", write_pdf(objs))
        self.assertEqual(self.text_of(epub).split(), ["a\u00e9", "b\u00e9"])

    def test_pdf_cmap_overlaps_keep_the_first_definition(self):
        # Where CMap entries overlap, each code keeps the mapping defined first; a later entry
        # loses only the codes already taken, never the rest of its range.
        font = b"<< /Type /Font /Subtype /Type1 /BaseFont /X /ToUnicode 6 0 R >>"
        cases = [
            # <20>-<40> first, then <30>-<7E> -> U+0430: 0x41.. take the second range.
            (b"2 beginbfrange <20> <40> <0020> <30> <7E> <0430> endbfrange", b"ABC xyz",
             "\u0441\u0442\u0443 \u0478\u0479\u047a"),
            # A bfchar at the first code of a later range takes only that code.
            (b"1 beginbfchar <20> <0020> endbfchar 1 beginbfrange <20> <7E> <0420> endbfrange", b"Hello World",
             "\u0448\u0465\u046c\u046c\u046f \u0457\u046f\u0472\u046c\u0464"),
            # A later range starting lower than an earlier one, inside and past it.
            (b"1 beginbfrange <41> <43> <0058> endbfrange 1 beginbfrange <40> <45> <0061> endbfrange", b"@ABCDE",
             "aXYZef"),
            # Nested: an inner range defined first splits an outer one into two pieces.
            (b"1 beginbfchar <42> <005A> endbfchar 1 beginbfrange <41> <44> <0061> endbfrange", b"ABCD", "aZcd"),
        ]
        for i, (ranges, shown, expected) in enumerate(cases):
            with self.subTest(i=i):
                cmap = b"1 begincodespacerange <00> <FF> endcodespacerange " + ranges
                data = one_page_pdf(b"BT /F1 12 Tf 72 700 Td (" + shown + b") Tj ET", font=font, extra=[pdf_stream(cmap)])
                result, epub = self.run_book(f"overlap{i}.pdf", data)
                self.assertEqual(self.text_of(epub).strip(), expected)

    def test_pdf_object_stream_thrash_is_bounded(self):
        # 2000 page-tree nodes alternate between two object streams of 1.9 MB decoded each, which do
        # not fit the object-stream cache together: each node would inflate 1.9 MB again (44 s on the
        # host). The decode budget stops it; progress comes while inflating, not only between reads.
        out = bytearray(b"%PDF-1.5\n")
        entries = {}

        def obj(num, body):
            entries[num] = (1, len(out), 0)
            out.extend(b"%d 0 obj\n" % num + body + b"\nendobj\n")

        leaves = list(range(10, 2010))
        obj(1, b"<< /Type /Catalog /Pages 2 0 R >>")
        obj(2, b"<< /Type /Pages /Kids [" + b" ".join(b"%d 0 R" % i for i in leaves) + b"] /Count 0 >>")
        for g in range(2):
            stm, pad = 3000 + g, 3002 + g
            members = leaves[g::2] + [pad]
            header, body = bytearray(), bytearray()
            for i, num in enumerate(members):
                header += b"%d %d " % (num, len(body))
                body += (b"(" + b"x" * (1900 * 1024) + b")" if num == pad else b"<< /Type /Pages /Kids [] /Count 0 >>")
                body += b"\n"
                entries[num] = (2, stm, i)
            data = zlib.compress(bytes(header) + bytes(body), 9)
            obj(stm, b"<< /Type /ObjStm /N %d /First %d /Length %d /Filter /FlateDecode >>\nstream\n" %
                (len(members), len(header), len(data)) + data + b"\nendstream")
        size = max(entries) + 2
        entries[size - 1] = (1, len(out), 0)
        rows = zlib.compress(b"".join(struct.pack(">BIH", *entries.get(n, (0, 0, 0xFFFF))) for n in range(size)))
        at = len(out)
        out += (b"%d 0 obj\n<< /Type /XRef /Size %d /W [1 4 2] /Filter /FlateDecode /Length %d /Root 1 0 R >>\n"
                b"stream\n" % (size - 1, size, len(rows)) + rows + b"\nendstream\nendobj\nstartxref\n%d\n%%%%EOF\n" % at)
        result, _ = self.run_book("objstm_thrash.pdf", bytes(out), expected="Unsupported", seconds=10)
        self.assertLess(float(result["max_gap_ms"]), 250)

    def test_pdf_long_strings_never_abort(self):
        # A 1 MB show string and a 1 MB /Title: longer than any string the lexer keeps (256 KB), so
        # they fail to parse instead of growing a std::string at every heap size.
        tj = one_page_pdf(b"BT /F1 12 Tf (" + b"a" * (1000 * 1024) + b") Tj ET 72 700 Td")
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                3: b"<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
                4: pdf_stream(b"BT /F1 12 Tf 72 700 Td (hello) Tj ET"),
                5: b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
                6: b"<< /Title (" + b"&" * (1024 * 1024 - 100) + b") /Author (x) >>"}
        title = write_pdf(objs, trailer=b"/Root 1 0 R /Info 6 0 R")
        # 32 operands of 250 KB each, held at once: 8 MB unless the page stops at its operand budget.
        many = one_page_pdf(b"BT /F1 12 Tf " + (b"(" + b"b" * (250 * 1024) + b") ") * 40 + b"Tj ET")
        for name, data in (("long_tj.pdf", tj), ("long_title.pdf", title), ("many_strings.pdf", many)):
            for budget in range(2 << 20, 7 << 20, 256 << 10):
                with self.subTest(name=name, budget=budget):
                    self.run_book(name, data, expected=None, budget=budget)

    def test_pdf_page_content_past_the_cap_keeps_its_text(self):
        # A vector-heavy page whose content decodes to 2.5 MB, over the 2 MB a stream may decode to:
        # the content is cut there, and the text before the cut is kept.
        body = b"BT /F1 12 Tf 72 700 Td (important words on a map page) Tj ET\n" + b"10 10 m 20 20 l S\n" * 140000
        result, epub = self.run_book("bigcontent.pdf", one_page_pdf(body))
        self.assertEqual(self.text_of(epub).split(), "important words on a map page".split())

    def test_pdf_hex_content_stream(self):
        # ASCIIHex doubles the stream: 1.2 MB of content is 2.4 MB encoded, over what a stream may
        # take raw; it is decoded while it is read rather than held whole.
        line = b"BT /F1 12 Tf 72 700 Td (word ) Tj ET\n"
        body = line * (1200 * 1024 // len(line))
        objs = {1: b"<< /Type /Catalog /Pages 2 0 R >>", 2: b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
                3: b"<< /Type /Page /Parent 2 0 R /Resources << /Font << /F1 5 0 R >> >> /Contents 4 0 R >>",
                4: pdf_stream(body.hex().encode() + b">", b" /Filter /ASCIIHexDecode"),
                5: b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"}
        result, epub = self.run_book("hex_content.pdf", write_pdf(objs))
        self.assertEqual(self.text_of(epub).split().count("word"), 1200 * 1024 // len(line))
        self.assertLess(int(result["peak"]), 4 * 1024 * 1024)

    def test_pdf_stream_over_its_cap_is_refused(self):
        # A ToUnicode map may decode to 1 MB. One a byte over is refused whole, also when the inflate
        # chunk that crosses the cap is its last: the text falls back to the font's encoding (Latin-1
        # here) instead of the map's Cyrillic.
        cmap = b"1 beginbfrange <61> <7A> <0430> endbfrange\n"
        for size, expected in ((1024 * 1024 - 64, "\u0430\u0431\u0432"), (1024 * 1024 + 1, "abc"),
                               (1024 * 1024 + 8192, "abc")):
            with self.subTest(size=size):
                padded = cmap + b"%" + b"x" * (size - len(cmap) - 2) + b"\n"
                font = b"<< /Type /Font /Subtype /Type1 /BaseFont /X /ToUnicode 6 0 R >>"
                data = one_page_pdf(b"BT /F1 12 Tf 72 700 Td (abc) Tj ET", font=font,
                                    extra=[pdf_stream(zlib.compress(padded), b" /Filter /FlateDecode")])
                result, epub = self.run_book(f"cap_{size}.pdf", data)
                self.assertEqual(self.text_of(epub).strip(), expected)

    def test_pdf_scan_is_encoded_in_place(self):
        # A 1550 x 1550 grayscale scan (2.3 MB of samples): the PNG is written over the samples, so
        # the conversion holds about one copy of the image, not two.
        side = 1550
        pixels = bytes((x * 7 + y) & 0xFF for y in range(side) for x in range(side))
        img = pdf_stream(zlib.compress(pixels), b" /Type /XObject /Subtype /Image /Width %d /Height %d "
                         b"/ColorSpace /DeviceGray /BitsPerComponent 8 /Filter /FlateDecode" % (side, side))
        data = one_page_pdf(b"q 100 0 0 100 0 0 cm /Im1 Do Q", extra=[img], resources=b"/XObject << /Im1 6 0 R >>")
        result, epub = self.run_book("scan1550.pdf", data)
        self.assertLess(int(result["peak"]), len(pixels) + 3 * 1024 * 1024)
        with zipfile.ZipFile(epub) as z:
            png = z.read([n for n in z.namelist() if n.endswith(".png")][0])
        self.assertEqual(parse_png(png)[4], pixels)

    def test_zip_write_failure_is_sticky(self):
        # After one failed write no later call succeeds and the archive is never finished, whichever
        # write it was: 3 per entry written whole, 5 per streamed entry (header, two pieces, patch).
        for n in range(1, 25):
            with self.subTest(failing_write=n):
                out = run("zipsticky", os.path.join(self.dir, f"z{n}.zip"), n).decode()
                self.assertEqual(out.split(), ["failed=1", "ok_after_failure=0", "finished=0"])


if __name__ == "__main__":
    HARNESS = sys.argv.pop(1)
    program = unittest.main(verbosity=2, exit=False)
    if REFERENCE:
        print(f"differential against {REFERENCE}: {DIFFERENTIAL}", file=sys.stderr)
    sys.exit(not program.result.wasSuccessful())
