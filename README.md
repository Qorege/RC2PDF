<p align="center">
  <img src="icon.png" alt="RC2PDF" width="84" />
</p>

<h1 align="center">RC2PDF</h1>

<p align="center">
  Lossless right-click image-to-PDF combiner for Windows — single standalone executable.
</p>

<p align="center">
  <img src="assets/screenshot.png" alt="RC2PDF Screenshot" width="392" />
</p>

---

## Features

- **1-Click Right-Click Combine**: Select one or multiple images in Windows Explorer, right-click (**Show more options** on Windows 11, or `Shift + Right-click`), and click **Combine to PDF**.
- **True Lossless Embedding**:
  - **JPEG / JFIF**: Embedded directly via PDF `/DCTDecode` with zero recompression and automatic EXIF orientation (`1–8`) transform handling.
  - **PNG / BMP / GIF / TIFF / WebP / ICO / HEIC / AVIF**: Losslessly encoded via `/FlateDecode` (RFC 1950/1951 zlib + PNG Up predictor) with full alpha transparency (`/SMask`), grayscale optimization, and multi-page TIFF support.
- **Natural Alphabetical Sorting**: Automatically orders selected files using Windows Explorer natural sorting (`page1`, `page2`, `page10`).
- **Auto-Named & Non-Overwriting**: Saves `<first_image>.pdf` (with `(1)`, `(2)` collision suffixes) directly in the same folder.
- **No Admin Required**: Installs cleanly per-user under `HKCU\Software\Classes` using an out-of-proc COM `IDropTarget` handler so large selections work in a single click.
- **Completion Notification**: Displays a non-intrusive bottom-right toast notification when finished; click it to highlight the created PDF in File Explorer.

## Usage

1. Download **`RC2PDF.exe`** from [Releases](https://github.com/Qorege/RC2PDF/releases) (or build from source).
2. Run `RC2PDF.exe` and click **Install** (click **Uninstall** anytime to remove the context menu).
3. In File Explorer, select your images → right-click → (**Show more options** on Windows 11) → **Combine to PDF**.

## Building from Source

Requires Visual Studio Build Tools (MSVC x64 + Windows 10/11 SDK) and Python with Pillow (`pip install pillow`) for generating `assets/app.ico`:

```bat
build.bat
```

Outputs a standalone static x64 `RC2PDF.exe` in the repository root.

### Verification

Run the automated test suite after building:

```bat
python tests\verify_rc2pdf.py
```
