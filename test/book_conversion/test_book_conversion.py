#!/usr/bin/env python3
"""End-to-end checks for the MOBI/PDF -> EPUB converters in lib/BookConvert.

Generates small MOBI and PDF samples, converts them with BookConversionHarness (built with
AddressSanitizer + UBSan), and checks the EPUBs with Python's zipfile and XML parsers and with
the firmware's own ZIP reader. Malformed and mutated inputs must be refused without a crash.

Usage: test_book_conversion.py PATH_TO_BookConversionHarness
"""
import html
import html.parser
import os
import re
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
ENV = dict(os.environ, ASAN_OPTIONS="detect_leaks=1:abort_on_error=0:exitcode=86",
           UBSAN_OPTIONS="print_stacktrace=1:halt_on_error=1:exitcode=87")


def run(*args, timeout=120):
    proc = subprocess.run([HARNESS, *map(str, args)], capture_output=True, timeout=timeout, env=ENV)
    if proc.returncode != 0:
        raise AssertionError(f"harness {args[0]} exited {proc.returncode}\n{proc.stderr.decode(errors='replace')[-4000:]}")
    return proc.stdout


def convert(src, cache, cmd="convert", extra=()):
    out = run(cmd, src, cache, os.path.join(cache, "converted.epub"), *extra).decode()
    fields = dict(kv.split("=") for kv in out.split())
    return fields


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


def build_mobi(text: bytes, *, title="Sample Book", author="Jane Writer", encoding=1252, compression=2,
               images=(), cover_index=None, encryption=0, version=6, text_length=None,
               zero_length_records=False, record_size=4096):
    chunks = [text[i:i + record_size] for i in range(0, len(text), record_size)] or [b""]
    records = []
    for chunk in chunks:
        body = palmdoc_compress(chunk) if compression == 2 else chunk
        records.append(body + b"\x00")  # multibyte trailing entry: no overlap bytes
    text_records = len(records)
    if zero_length_records:
        records.append(b"")  # zero-length padding between text and images
    first_image = len(records) + 1
    records += list(images)
    if zero_length_records:
        records.append(b"")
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
    struct.pack_into(">II", header, 112, 0, 0)
    struct.pack_into(">I", header, 128, 0x40)
    struct.pack_into(">HH", header, 208, 1, len(records))
    struct.pack_into(">H", header, 242, 1)  # extra data flags: multibyte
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
        # The firmware's own ZIP reader must read the same bytes.
        testcase.assertEqual(run("readzip", path, rootfile), z.read(rootfile))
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
        struct.pack_into(">H", huff, 78 + 8 * 4 + 2, 17480)  # HUFF/CDIC with no dictionary records
        rec0 = struct.unpack_from(">I", valid, 78)[0]
        struct.pack_into(">H", huff, rec0, 17480)
        cases["huff_without_cdic.mobi"] = (bytes(huff), "Unsupported")
        for name, (data, expected) in cases.items():
            with self.subTest(name):
                src = self.write(name, data)
                cache = os.path.join(self.dir, "cache_" + name)
                self.assertEqual(convert(src, cache)["result"], expected)
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub")))
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub.tmp")))

    def test_fuzzed_mobi_never_crashes(self):
        src = self.write("seed.mobi", self.sample())
        work = os.path.join(self.dir, "fuzz")
        os.mkdir(work)
        out = run("fuzz", src, work, 2000, 1234, timeout=900).decode()
        self.assertTrue(out.startswith("fuzz-done"), out)
        print(out.strip(), file=sys.stderr)
        check_fuzz_outputs(self, work)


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

    def test_cached_conversion_is_reused_and_invalidated(self):
        book = build_mobi(SAMPLE_HTML.encode("cp1252"), compression=1)
        src = self.write("book.mobi", book)
        cache = os.path.join(self.dir, "cache")
        first = convert(src, cache)
        self.assertEqual(first["result"], "Ok")
        self.assertGreater(int(first["progress_calls"]), 0)
        again = convert(src, cache)
        self.assertEqual(again, {"result": "Ok", "progress_calls": "0", "last": "-1", "monotonic": "1"})

        # Same size, different bytes: the content fingerprint forces a new conversion, and
        # derived caches go while the reading position stays.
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
        with open(os.path.join(cache, "progress.bin"), "rb") as f:
            self.assertEqual(f.read(), b"\x01\x00\x02\x00")
        _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
        self.assertIn("BRIGHT", texts[0])

        # A different converter version in the tag also forces a new conversion.
        tag_path = os.path.join(cache, "converted.tag")
        with open(tag_path, "r+b") as f:
            tag = bytearray(f.read())
            tag[4] ^= 0x01
            f.seek(0)
            f.write(tag)
        self.assertGreater(int(convert(src, cache)["progress_calls"]), 0)

    def test_same_book_on_two_devices_converts_to_identical_epubs(self):
        # Positions sync as XPaths into the converted EPUB, so the same source must give the
        # same bytes wherever it lives.
        book = build_mobi(SAMPLE_HTML.encode("cp1252"), images=[build_gif(5, 6, GIF_PALETTE, GIF_INDICES)])
        a = self.write("a.mobi", book)
        os.makedirs(os.path.join(self.dir, "other/dir"))
        b = self.write("other/dir/renamed.mobi", book)
        for src, cache in ((a, "ca"), (b, "cb")):
            self.assertEqual(convert(src, os.path.join(self.dir, cache))["result"], "Ok")
        with open(os.path.join(self.dir, "ca/converted.epub"), "rb") as f1, \
                open(os.path.join(self.dir, "cb/converted.epub"), "rb") as f2:
            self.assertEqual(f1.read(), f2.read())

    def test_cancel_and_disk_full_leave_no_epub(self):
        sentence = "Some filler text for a longer book. "
        book = build_mobi(("<p>" + sentence * 20000 + "</p>").encode())
        src = self.write("big.mobi", book)
        for cmd, extra, expected in (("cancel", (50,), "Cancelled"), ("cancel", (0,), "Cancelled"),
                                     ("diskfull", (3000,), "WriteFailed"), ("diskfull", (200000,), "WriteFailed")):
            with self.subTest(f"{cmd} {extra}"):
                cache = os.path.join(self.dir, f"cache_{cmd}_{extra[0]}")
                self.assertEqual(convert(src, cache, cmd, extra)["result"], expected)
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub")))
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub.tmp")))
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.tag")))
                # The next open converts normally.
                self.assertEqual(convert(src, cache)["result"], "Ok")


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
            # A Form XObject that inflates past the decode limit, drawn 600,000 times.
            "bomb_form.pdf": {
                3: b"<< /Type /Page /Parent 2 0 R " + page_res + b" /Contents 4 0 R >>",
                4: stream(zlib.compress(b"BT /F1 12 Tf 72 700 Td (top) Tj ET " + b"/F Do " * 600000), b" /Filter /FlateDecode"),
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
                4: stream(zlib.compress(b"BT /F1 12 Tf 72 700 Td (top) Tj ET " + b"[" * 1000000 + b"<" * 1000000 +
                                        b"(" * 1500000), b" /Filter /FlateDecode"),
                5: stream(b"BT /F1 12 Tf (form) Tj ET", b" /Type /XObject /Subtype /Form /BBox [0 0 1 1]"),
                6: font,
            },
            # A 200,000-element operand and a 200,000-element page entry.
            "huge_array.pdf": {
                3: b"<< /Type /Page /Parent 2 0 R " + page_res + b" /Contents 4 0 R /Annots [" + b"0 " * 200000 + b"] >>",
                4: stream(b"BT /F1 12 Tf 72 700 Td [" + b"(a) 1 " * 200000 + b"] TJ ET"),
                5: stream(b"BT /F1 12 Tf (form) Tj ET", b" /Type /XObject /Subtype /Form /BBox [0 0 1 1]"),
                6: font,
            },
        }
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
                if result == "Ok":
                    _, texts, _, _ = check_epub(self, os.path.join(cache, "converted.epub"))
                    self.assertLess(sum(len(t) for t in texts), 2 * 1024 * 1024)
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
            "page_tree_cycle.pdf": (valid.replace(b"/Type /Pages /Kids [", b"/Type /Pages /Kids [2 0 R "), None),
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

    def test_cancel_and_disk_full_leave_no_epub(self):
        src = self.write("long.pdf", build_pdf(self.PAGES * 3))
        for cmd, extra, expected in (("cancel", (40,), "Cancelled"), ("diskfull", (5000,), "WriteFailed")):
            with self.subTest(cmd):
                cache = os.path.join(self.dir, "cache_" + cmd)
                self.assertEqual(convert(src, cache, cmd, extra)["result"], expected)
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub")))
                self.assertFalse(os.path.exists(os.path.join(cache, "converted.epub.tmp")))
                self.assertEqual(convert(src, cache)["result"], "Ok")

    def test_fuzzed_pdf_never_crashes(self):
        gray = bytes(range(0, 256, 16))
        images = {1: [("Im1", b"<< /Type /XObject /Subtype /Image /Width 4 /Height 4 /ColorSpace /DeviceGray "
                                b"/BitsPerComponent 8 /Filter /FlateDecode", zlib.compress(gray))]}
        for xref_stream in (False, True):
            src = self.write(f"seed{int(xref_stream)}.pdf",
                             build_pdf(self.PAGES[:3], title="Fuzz", images=images, xref_stream=xref_stream))
            work = os.path.join(self.dir, f"fuzz{int(xref_stream)}")
            os.mkdir(work)
            out = run("fuzz", src, work, 2000, 99 + xref_stream, timeout=900).decode()
            self.assertTrue(out.startswith("fuzz-done"), out)
            print(out.strip(), file=sys.stderr)
            check_fuzz_outputs(self, work)


if __name__ == "__main__":
    HARNESS = sys.argv.pop(1)
    unittest.main(verbosity=2)
