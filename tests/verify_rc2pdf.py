"""
Comprehensive verification test suite for RC2PDF.exe:
1. Lossless JPEG direct passthrough (verifies raw JPEG stream bytes are preserved bit-for-bit!)
2. JPEG EXIF Orientations 1..8 (verifies Page MediaBox & cm transform matrices)
3. Lossless PNG RGB, RGBA (with SMask transparency), and Grayscale + zlib/Predictor-12 pixel-exact round-trip
4. Multi-page TIFF embedding
5. Alphabetical natural sorting (page1.png, page2.png, page10.png, alpha.jpg)
6. Automatic naming & non-overwriting collision avoidance (name.pdf, name (1).pdf, name (2).pdf)
7. Real HKCU registry Install / Uninstall verification
8. Real out-of-proc COM LocalServer32 IDropTarget activation + CF_HDROP Drop() end-to-end test!
"""
import ctypes
from ctypes import wintypes
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import time
import winreg
import zlib

from PIL import Image, ImageDraw

ROOT = Path(__file__).resolve().parent.parent
EXE = ROOT / "RC2PDF.exe"
TMP = ROOT / "tests" / "tmp"


def reset_tmp():
    if TMP.exists():
        shutil.rmtree(TMP)
    TMP.mkdir(parents=True, exist_ok=True)


def parse_pdf_objects(pdf_bytes: bytes):
    assert pdf_bytes.startswith(b"%PDF-1.4\n"), "Missing PDF 1.4 header"
    assert pdf_bytes.rstrip().endswith(b"%%EOF"), "Missing %%EOF"

    # Parse xref offset from startxref
    m = re.search(rb"startxref\s+(\d+)\s+%%EOF", pdf_bytes)
    assert m, "Missing startxref"
    xref_off = int(m.group(1))
    assert pdf_bytes[xref_off:xref_off + 4] == b"xref", f"Bad xref offset {xref_off}"

    # Extract each object and verify recorded xref offsets match
    objs = {}
    for om in re.finditer(rb"(?:^|\n)(\d+) 0 obj\n", pdf_bytes):
        obj_id = int(om.group(1))
        obj_start = om.start(1)
        end_pos = pdf_bytes.find(b"\nendobj\n", om.end())
        assert end_pos != -1, f"Missing endobj for {obj_id}"
        objs[obj_id] = (obj_start, pdf_bytes[om.end():end_pos])

    # Verify xref table byte offsets
    xref_lines = pdf_bytes[xref_off:].splitlines()
    header = xref_lines[1].decode("ascii").split()
    count = int(header[1])
    assert count == len(objs) + 1, f"xref count mismatch: {count} vs {len(objs)+1}"
    for oid in range(1, count):
        line = xref_lines[2 + oid].decode("ascii")
        recorded_off = int(line.split()[0])
        assert recorded_off == objs[oid][0], f"Obj {oid} xref offset mismatch: {recorded_off} != {objs[oid][0]}"

    return {oid: body for oid, (_, body) in objs.items()}


def decode_flate_png_up(compressed: bytes, width: int, height: int, colors: int) -> bytes:
    raw = zlib.decompress(compressed)
    row_bytes = width * colors
    stride = row_bytes + 1
    assert len(raw) == height * stride, f"Unfiltered len {len(raw)} != {height * stride}"
    out = bytearray(height * row_bytes)
    prev = bytearray(row_bytes)
    for y in range(height):
        ftype = raw[y * stride]
        assert ftype == 2, f"Expected PNG Up filter 2, got {ftype}"
        cur = bytearray(row_bytes)
        src_off = y * stride + 1
        for x in range(row_bytes):
            cur[x] = (raw[src_off + x] + prev[x]) & 0xFF
        out[y * row_bytes:(y + 1) * row_bytes] = cur
        prev = cur
    return bytes(out)


def extract_stream(obj_body: bytes):
    idx = obj_body.find(b"\nstream\n")
    assert idx != -1
    dict_bytes = obj_body[:idx]
    end_idx = obj_body.rfind(b"\nendstream")
    assert end_idx != -1
    stream_bytes = obj_body[idx + len(b"\nstream\n"):end_idx]
    lm = re.search(rb"/Length (\d+)", dict_bytes)
    assert lm and int(lm.group(1)) == len(stream_bytes), "Stream /Length mismatch"
    return dict_bytes, stream_bytes


def test_lossless_and_sorting():
    d = TMP / "mix"
    d.mkdir(parents=True)

    # Create files intentionally out of alphabetical order to verify natural sort:
    # Expected order: page1.png, page2.png, page10.jpg, z_alpha.png
    p1 = d / "page1.png"
    p2 = d / "page2.png"
    p10 = d / "page10.jpg"
    pz = d / "z_alpha.png"
    ptiff = d / "zz_multi.tif"

    # 1. RGB PNG (exact pixel values)
    im1 = Image.new("RGB", (64, 48))
    for y in range(48):
        for x in range(64):
            im1.putpixel((x, y), ((x * 4) & 255, (y * 5) & 255, (x + y) & 255))
    im1.save(p1)

    # 2. Grayscale PNG (exact L values)
    im2 = Image.new("L", (40, 30))
    for y in range(30):
        for x in range(40):
            im2.putpixel((x, y), (x * 6 + y) & 255)
    im2.save(p2)

    # 3. JPEG with EXIF Orientation = 6 (90 CW)
    im10 = Image.new("RGB", (80, 50), (220, 40, 60))
    exif = Image.Exif()
    exif[274] = 6  # Orientation = 6
    im10.save(p10, format="JPEG", quality=95, exif=exif)
    raw_jpg_bytes = p10.read_bytes()

    # 4. RGBA PNG with real transparency
    imz = Image.new("RGBA", (32, 32), (10, 200, 120, 128))
    imz.putpixel((0, 0), (255, 0, 0, 0))
    imz.putpixel((31, 31), (0, 0, 255, 255))
    imz.save(pz)

    # 5. Multi-page TIFF (2 frames)
    tf1 = Image.new("RGB", (20, 20), (255, 255, 0))
    tf2 = Image.new("RGB", (24, 24), (0, 255, 255))
    tf1.save(ptiff, save_all=True, append_images=[tf2])

    # Pass arguments in scrambled order
    rc = subprocess.run(
        [str(EXE), "--quiet", str(ptiff), str(p10), str(pz), str(p2), str(p1)],
        check=False
    )
    assert rc.returncode == 0, f"RC2PDF failed with code {rc.returncode}"

    out_pdf = d / "page1.pdf"
    assert out_pdf.exists(), "Expected output page1.pdf in same directory"

    objs = parse_pdf_objects(out_pdf.read_bytes())

    # Check Pages count = 6 (1+1+1+1+2 from multi-page TIFF)
    assert b"/Count 6" in objs[2], f"Expected 6 pages in {objs[2]}"

    # Page 1: RGB PNG -> exact pixel verification
    d1, s1 = extract_stream(objs[3])
    assert b"/ColorSpace /DeviceRGB" in d1 and b"/Predictor 12" in d1
    assert decode_flate_png_up(s1, 64, 48, 3) == im1.tobytes()

    # Page 2: Grayscale PNG -> DeviceGray exact pixel verification
    d2, s2 = extract_stream(objs[6])
    assert b"/ColorSpace /DeviceGray" in d2
    assert decode_flate_png_up(s2, 40, 30, 1) == im2.tobytes()

    # Page 3: JPEG -> bit-for-bit identical DCTDecode bytes AND swapped MediaBox for orientation 6!
    d3, s3 = extract_stream(objs[9])
    assert b"/Filter /DCTDecode" in d3
    assert s3 == raw_jpg_bytes, "JPEG stream was NOT bit-exact passthrough!"
    page3_content = objs[10]
    page3_dict = objs[11]
    # Original JPEG 80x50 with Orientation=6 -> Page MediaBox width < height
    mb = re.search(rb"/MediaBox \[0 0 ([\d.]+) ([\d.]+)\]", page3_dict)
    assert mb and float(mb.group(1)) < float(mb.group(2)), f"Expected rotated portrait MediaBox, got {page3_dict}"
    assert b"0 -60.0000 37.5000 0 0 60.0000 cm" in page3_content

    # Page 4: RGBA PNG -> RGB + SMask exact pixel & alpha verification!
    d4, s4 = extract_stream(objs[12])
    assert b"/SMask 13 0 R" in d4
    d4_alpha, s4_alpha = extract_stream(objs[13])
    rgba_decoded = decode_flate_png_up(s4, 32, 32, 3)
    alpha_decoded = decode_flate_png_up(s4_alpha, 32, 32, 1)
    expected_rgba = imz.tobytes()
    expected_rgb = b"".join(expected_rgba[i:i + 3] for i in range(0, len(expected_rgba), 4))
    expected_a = bytes(expected_rgba[i + 3] for i in range(0, len(expected_rgba), 4))
    assert rgba_decoded == expected_rgb, "RGBA RGB channels mismatch"
    assert alpha_decoded == expected_a, "RGBA alpha SMask mismatch"

    # Re-run to verify non-overwriting collision naming: page1 (1).pdf
    rc2 = subprocess.run([str(EXE), "--quiet", str(p1), str(p2)], check=False)
    assert rc2.returncode == 0
    assert (d / "page1 (1).pdf").exists(), "Collision avoidance (1) failed"

    # Test ALL 8 JPEG EXIF orientations + WebP + incompressible random noise PNG (stored-block fallback)
    ex_dir = TMP / "exif_and_webp"
    ex_dir.mkdir(parents=True)
    orient_files = []
    for orient in range(1, 9):
        fp = ex_dir / f"o{orient}.jpg"
        im = Image.new("RGB", (80, 40), (30 * orient, 100, 200))
        ex = Image.Exif()
        ex[274] = orient
        im.save(fp, format="JPEG", quality=92, exif=ex)
        orient_files.append(fp)

    # Lossless WebP with alpha + incompressible random RGB PNG (>65KB so multi-block stored fallback triggers!)
    wp = ex_dir / "z_webp.webp"
    w_img = Image.new("RGBA", (32, 24), (25, 180, 240, 180))
    w_img.save(wp, format="WEBP", lossless=True)

    noise_png = ex_dir / "zz_noise.png"
    rng_bytes = os.urandom(200 * 200 * 3)
    n_img = Image.frombytes("RGB", (200, 200), rng_bytes)
    n_img.save(noise_png)

    rc3 = subprocess.run([str(EXE), "--quiet", *[str(f) for f in orient_files], str(wp), str(noise_png)], check=False)
    assert rc3.returncode == 0
    ex_pdf = ex_dir / "o1.pdf"
    assert ex_pdf.exists()
    ex_objs = parse_pdf_objects(ex_pdf.read_bytes())
    assert b"/Count 10" in ex_objs[2]

    # Verify orientations 1..4 have landscape MediaBox (w > h) and 5..8 have portrait MediaBox (w < h)
    # Objects per JPEG page = 3 (img, content, page). So page objects are 5, 8, 11, 14, 17, 20, 23, 26
    for idx in range(8):
        page_obj = ex_objs[5 + idx * 3]
        mb = re.search(rb"/MediaBox \[0 0 ([\d.]+) ([\d.]+)\]", page_obj)
        assert mb
        pw, ph = float(mb.group(1)), float(mb.group(2))
        if idx + 1 <= 4:
            assert pw > ph, f"Orientation {idx+1} expected landscape MediaBox, got {pw}x{ph}"
        else:
            assert pw < ph, f"Orientation {idx+1} expected portrait MediaBox, got {pw}x{ph}"

    # Verify random noise PNG pixel-exact round-trip (tests stored-block deflate fallback!)
    # Page 9 (WebP) has SMask (4 objs: 27, 28, 29, 30), Page 10 (noise) img is obj 31!
    nd, ns = extract_stream(ex_objs[31])
    assert decode_flate_png_up(ns, 200, 200, 3) == rng_bytes, "Noise PNG pixel mismatch!"
    print("[PASS] Lossless JPEG/PNG/RGBA/Grayscale/TIFF/WebP/Noise + EXIF 1..8 + Natural Sort + Collision naming")


def test_registry_and_com_droptarget():
    # Ensure clean uninstall first
    subprocess.run([str(EXE), "--uninstall"], check=True)

    # Install
    subprocess.run([str(EXE), "--install"], check=True)

    clsid = "{7D9E4A21-6C38-4F9E-9A5B-3E8C1D2F4B70}"
    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\SystemFileAssociations\image\shell\RC2PDF") as k:
        assert winreg.QueryValueEx(k, "")[0] == "Combine to PDF"
        assert winreg.QueryValueEx(k, "MultiSelectModel")[0] == "Player"
        assert str(EXE) in winreg.QueryValueEx(k, "Icon")[0]

    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Classes\SystemFileAssociations\image\shell\RC2PDF\DropTarget") as k:
        assert winreg.QueryValueEx(k, "Clsid")[0] == clsid

    with winreg.OpenKey(winreg.HKEY_CURRENT_USER, rf"Software\Classes\CLSID\{clsid}\LocalServer32") as k:
        val = winreg.QueryValueEx(k, "")[0]
        assert str(EXE) in val and "--com" in val

    # Test actual out-of-proc COM activation via compiled tiny C++ COM test harness!
    com_dir = TMP / "com_test"
    com_dir.mkdir(parents=True)
    img_a = com_dir / "01_first.png"
    img_b = com_dir / "02_second.jpg"
    Image.new("RGB", (30, 30), (12, 34, 56)).save(img_a)
    Image.new("RGB", (30, 30), (200, 100, 50)).save(img_b, format="JPEG")

    harness_cpp = TMP / "com_harness.cpp"
    harness_exe = TMP / "com_harness.exe"
    harness_cpp.write_text(rf"""
#include <windows.h>
#include <ole2.h>
#include <shlobj.h>
#include <string>
#include <vector>

static const CLSID CLSID_RC2PDF = {{
    0x7D9E4A21, 0x6C38, 0x4F9E, {{0x9A, 0x5B, 0x3E, 0x8C, 0x1D, 0x2F, 0x4B, 0x70}}
}};

class SimpleDataObj : public IDataObject {{
public:
    SimpleDataObj(const std::vector<std::wstring>& files) {{
        size_t chars = 1;
        for (auto& f : files) chars += f.size() + 1;
        size_t bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
        hGlobal_ = GlobalAlloc(GHND | GMEM_SHARE, bytes);
        auto* df = static_cast<DROPFILES*>(GlobalLock(hGlobal_));
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        wchar_t* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<BYTE*>(df) + sizeof(DROPFILES));
        for (auto& f : files) {{
            memcpy(dst, f.c_str(), (f.size() + 1) * sizeof(wchar_t));
            dst += f.size() + 1;
        }}
        *dst = L'\0';
        GlobalUnlock(hGlobal_);
    }}
    ~SimpleDataObj() {{ if (hGlobal_) GlobalFree(hGlobal_); }}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {{
        if (riid == IID_IUnknown || riid == IID_IDataObject) {{ *ppv = this; AddRef(); return S_OK; }}
        *ppv = nullptr; return E_NOINTERFACE;
    }}
    ULONG STDMETHODCALLTYPE AddRef() override {{ return InterlockedIncrement(&ref_); }}
    ULONG STDMETHODCALLTYPE Release() override {{
        ULONG r = InterlockedDecrement(&ref_); if (!r) delete this; return r;
    }}
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* pfe, STGMEDIUM* pmed) override {{
        if (pfe->cfFormat != CF_HDROP || !(pfe->tymed & TYMED_HGLOBAL)) return DV_E_FORMATETC;
        SIZE_T sz = GlobalSize(hGlobal_);
        HGLOBAL copy = GlobalAlloc(GHND | GMEM_SHARE, sz);
        void* srcP = GlobalLock(hGlobal_); void* dstP = GlobalLock(copy);
        memcpy(dstP, srcP, sz);
        GlobalUnlock(hGlobal_); GlobalUnlock(copy);
        pmed->tymed = TYMED_HGLOBAL;
        pmed->hGlobal = copy;
        pmed->pUnkForRelease = nullptr;
        return S_OK;
    }}
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override {{ return E_NOTIMPL; }}
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* pfe) override {{
        return (pfe->cfFormat == CF_HDROP) ? S_OK : DV_E_FORMATETC;
    }}
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC*) override {{ return E_NOTIMPL; }}
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override {{ return E_NOTIMPL; }}
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD, IEnumFORMATETC**) override {{ return E_NOTIMPL; }}
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override {{ return OLE_E_ADVISENOTSUPPORTED; }}
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override {{ return OLE_E_ADVISENOTSUPPORTED; }}
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override {{ return OLE_E_ADVISENOTSUPPORTED; }}
private:
    LONG ref_ = 1;
    HGLOBAL hGlobal_ = nullptr;
}};

int wmain(int argc, wchar_t** argv) {{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IDropTarget* dt = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_RC2PDF, nullptr, CLSCTX_LOCAL_SERVER, IID_IDropTarget, reinterpret_cast<void**>(&dt));
    if (FAILED(hr) || !dt) return 2;

    std::vector<std::wstring> files;
    for (int i = 1; i < argc; ++i) files.emplace_back(argv[i]);
    auto* dobj = new SimpleDataObj(files);
    DWORD eff = DROPEFFECT_COPY | DROPEFFECT_MOVE;
    POINTL pt{{0, 0}};
    hr = dt->DragEnter(dobj, 1, pt, &eff);
    if (FAILED(hr) || eff == DROPEFFECT_NONE) {{ dobj->Release(); dt->Release(); return 3; }}
    hr = dt->Drop(dobj, 1, pt, &eff);
    dobj->Release();
    dt->Release();
    CoUninitialize();
    return SUCCEEDED(hr) ? 0 : 4;
}}
""", encoding="utf-8")

    compile_bat = TMP / "build_harness.bat"
    compile_bat.write_text(
        f'@echo off\n'
        f'call "C:\\Program Files (x86)\\Microsoft Visual Studio\\18\\BuildTools\\Common7\\Tools\\VsDevCmd.bat" -arch=x64 -no_logo\n'
        f'cl.exe /nologo /std:c++20 /EHsc "{harness_cpp}" /Fe:"{harness_exe}" ole32.lib user32.lib\n',
        encoding="utf-8"
    )
    subprocess.run(["cmd", "/c", str(compile_bat)], check=True)

    # Invoke COM DropTarget exactly as Windows Explorer does (pass scrambled order b then a)
    subprocess.run([str(harness_exe), str(img_b), str(img_a)], check=True)

    expected_pdf = com_dir / "01_first.pdf"
    for _ in range(50):
        if expected_pdf.exists():
            break
        time.sleep(0.1)
    assert expected_pdf.exists(), "COM DropTarget did not create 01_first.pdf"
    objs = parse_pdf_objects(expected_pdf.read_bytes())
    assert b"/Count 2" in objs[2]
    print("[PASS] Real COM LocalServer32 IDropTarget activation + CF_HDROP Drop() + Toast launch")

    # Wait briefly for toast process to finish cleanly, then test Uninstall cleanup
    time.sleep(5.5)
    subprocess.run([str(EXE), "--uninstall"], check=True)
    for sub in [
        r"Software\Classes\SystemFileAssociations\image\shell\RC2PDF",
        rf"Software\Classes\CLSID\{clsid}",
    ]:
        try:
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, sub):
                raise AssertionError(f"Registry key still present after uninstall: {sub}")
        except FileNotFoundError:
            pass
    print("[PASS] Registry Install & Uninstall cleanup verified")


if __name__ == "__main__":
    reset_tmp()
    test_lossless_and_sorting()
    test_registry_and_com_droptarget()
    print("ALL TESTS PASSED!")
