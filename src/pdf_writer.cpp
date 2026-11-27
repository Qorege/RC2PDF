#include "pdf_writer.hpp"
#include "zlib_deflate.hpp"

#include <windows.h>
#include <shlwapi.h>
#include <wincodec.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <format>
#include <limits>
#include <string>
#include <vector>

#pragma comment(lib, "shlwapi.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

namespace rc2pdf {
namespace {

template <typename T>
struct ComPtr {
    T* ptr = nullptr;
    ComPtr() = default;
    ~ComPtr() { reset(); }
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ComPtr(ComPtr&& other) noexcept : ptr(other.ptr) { other.ptr = nullptr; }
    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            reset();
            ptr = other.ptr;
            other.ptr = nullptr;
        }
        return *this;
    }
    void reset() {
        if (ptr) {
            ptr->Release();
            ptr = nullptr;
        }
    }
    T** put() {
        reset();
        return &ptr;
    }
    T* get() const { return ptr; }
    T* operator->() const { return ptr; }
    explicit operator bool() const { return ptr != nullptr; }
};

struct PageImage {
    enum class Kind {
        JpegDirect,
        FlatePixels
    };

    Kind kind = Kind::FlatePixels;
    uint32_t width = 0;
    uint32_t height = 0;
    double dpiX = 96.0;
    double dpiY = 96.0;
    int orientation = 1; // EXIF 1..8 (only non-1 for JpegDirect; WIC applies rotation cleanly)

    // Color model
    int colorComponents = 3; // 1 = Gray, 3 = RGB, 4 = CMYK
    bool adobeInvertCmyk = false;

    // Raw JPEG stream (for JpegDirect) or compressed FlateDecode stream (with PNG Up predictor)
    std::vector<uint8_t> dataStream;

    // Optional soft-mask alpha stream (FlateDecode + PNG Up predictor, 1 component)
    bool hasAlpha = false;
    std::vector<uint8_t> alphaStream;
};

uint16_t readU16BE(const uint8_t* p) {
    return (static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]);
}

uint16_t readU16(const uint8_t* p, bool littleEndian) {
    if (littleEndian) {
        return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    }
    return readU16BE(p);
}

uint32_t readU32(const uint8_t* p, bool littleEndian) {
    if (littleEndian) {
        return static_cast<uint32_t>(p[0]) |
               (static_cast<uint32_t>(p[1]) << 8) |
               (static_cast<uint32_t>(p[2]) << 16) |
               (static_cast<uint32_t>(p[3]) << 24);
    }
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

bool readFileBytes(const std::wstring& path, std::vector<uint8_t>& out) {
    HANDLE hFile = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER size{};
    if (!GetFileSizeEx(hFile, &size) || size.QuadPart <= 0 || size.QuadPart > 512LL * 1024 * 1024) {
        CloseHandle(hFile);
        return false;
    }

    out.resize(static_cast<size_t>(size.QuadPart));
    size_t totalRead = 0;
    while (totalRead < out.size()) {
        DWORD toRead = static_cast<DWORD>(std::min<size_t>(out.size() - totalRead, 16 * 1024 * 1024));
        DWORD readBytes = 0;
        if (!ReadFile(hFile, out.data() + totalRead, toRead, &readBytes, nullptr) || readBytes == 0) {
            CloseHandle(hFile);
            return false;
        }
        totalRead += readBytes;
    }

    CloseHandle(hFile);
    return true;
}

bool writeAllBytes(HANDLE hFile, const void* data, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(data);
    size_t writtenTotal = 0;
    while (writtenTotal < len) {
        DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - writtenTotal, 16 * 1024 * 1024));
        DWORD written = 0;
        if (!WriteFile(hFile, p + writtenTotal, chunk, &written, nullptr) || written == 0) {
            return false;
        }
        writtenTotal += written;
    }
    return true;
}

double sanitizeDpi(double dpi) {
    if (!std::isfinite(dpi) || dpi < 36.0 || dpi > 2400.0) {
        return 96.0;
    }
    return dpi;
}

void parseExifApp1(const uint8_t* payload, size_t len, int& orientation, double& dpiX, double& dpiY) {
    // Exif\0\0 + TIFF header (min 14 bytes)
    if (len < 14 || std::memcmp(payload, "Exif\0\0", 6) != 0) return;

    const uint8_t* tiff = payload + 6;
    size_t tiffLen = len - 6;
    if (tiffLen < 8) return;

    bool le = false;
    if (tiff[0] == 'I' && tiff[1] == 'I') le = true;
    else if (tiff[0] == 'M' && tiff[1] == 'M') le = false;
    else return;

    if (readU16(tiff + 2, le) != 42) return;
    uint32_t ifd0Offset = readU32(tiff + 4, le);
    if (ifd0Offset + 2 > tiffLen) return;

    uint16_t count = readU16(tiff + ifd0Offset, le);
    size_t entryPos = ifd0Offset + 2;

    double rawX = 0.0, rawY = 0.0;
    uint16_t resUnit = 2; // default inches

    auto readRational = [&](uint32_t offset) -> double {
        if (offset + 8 > tiffLen) return 0.0;
        uint32_t num = readU32(tiff + offset, le);
        uint32_t den = readU32(tiff + offset + 4, le);
        return den != 0 ? static_cast<double>(num) / static_cast<double>(den) : 0.0;
    };

    for (uint16_t i = 0; i < count; ++i) {
        if (entryPos + 12 > tiffLen) break;
        const uint8_t* e = tiff + entryPos;
        uint16_t tag = readU16(e, le);
        uint16_t type = readU16(e + 2, le);
        uint32_t valCount = readU32(e + 4, le);
        uint32_t valOrOff = readU32(e + 8, le);

        if (tag == 0x0112 && type == 3 && valCount >= 1) { // Orientation (SHORT)
            uint16_t orient = readU16(e + 8, le);
            if (orient >= 1 && orient <= 8) {
                orientation = static_cast<int>(orient);
            }
        } else if (tag == 0x011A && type == 5 && valCount == 1) { // XResolution (RATIONAL)
            rawX = readRational(valOrOff);
        } else if (tag == 0x011B && type == 5 && valCount == 1) { // YResolution (RATIONAL)
            rawY = readRational(valOrOff);
        } else if (tag == 0x0128 && type == 3 && valCount >= 1) { // ResolutionUnit
            resUnit = readU16(e + 8, le);
        }

        entryPos += 12;
    }

    if (rawX > 0.0 && rawY > 0.0) {
        double scale = (resUnit == 3) ? 2.54 : 1.0; // 3 = cm -> convert to inch
        if (resUnit == 2 || resUnit == 3) {
            dpiX = rawX * scale;
            dpiY = rawY * scale;
        }
    }
}

bool tryLoadJpegDirect(const std::vector<uint8_t>& fileBytes, PageImage& out) {
    if (fileBytes.size() < 4 || fileBytes[0] != 0xFF || fileBytes[1] != 0xD8) {
        return false;
    }

    size_t pos = 2;
    bool foundSof = false;
    uint8_t sofMarker = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    int components = 0;
    int precision = 0;
    int orientation = 1;
    double jfifDpiX = 0.0, jfifDpiY = 0.0;
    double exifDpiX = 0.0, exifDpiY = 0.0;
    bool hasAdobeApp14 = false;
    uint8_t adobeTransform = 0;

    while (pos < fileBytes.size()) {
        if (fileBytes[pos] != 0xFF) {
            return false;
        }
        while (pos < fileBytes.size() && fileBytes[pos] == 0xFF) {
            ++pos;
        }
        if (pos >= fileBytes.size()) break;
        uint8_t marker = fileBytes[pos++];

        if (marker == 0x00 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
            continue; // standalone markers
        }
        if (marker == 0xD9) { // EOI before SOS -> invalid
            break;
        }
        if (marker == 0xDA) { // SOS: scan data starts; stop header parsing
            break;
        }

        if (pos + 2 > fileBytes.size()) return false;
        uint16_t segLen = readU16BE(&fileBytes[pos]);
        if (segLen < 2 || pos + segLen > fileBytes.size()) return false;
        const uint8_t* seg = &fileBytes[pos + 2];
        size_t payloadLen = segLen - 2;

        if (marker == 0xE0 && payloadLen >= 12 && std::memcmp(seg, "JFIF\0", 5) == 0) {
            uint8_t units = seg[7];
            uint16_t xDensity = readU16BE(seg + 8);
            uint16_t yDensity = readU16BE(seg + 10);
            if (units == 1 && xDensity > 0 && yDensity > 0) {
                jfifDpiX = xDensity;
                jfifDpiY = yDensity;
            } else if (units == 2 && xDensity > 0 && yDensity > 0) {
                jfifDpiX = xDensity * 2.54;
                jfifDpiY = yDensity * 2.54;
            }
        } else if (marker == 0xE1) {
            parseExifApp1(seg, payloadLen, orientation, exifDpiX, exifDpiY);
        } else if (marker == 0xEE && payloadLen >= 12 && std::memcmp(seg, "Adobe", 5) == 0) {
            hasAdobeApp14 = true;
            adobeTransform = seg[11];
        } else if ((marker >= 0xC0 && marker <= 0xC3) ||
                   (marker >= 0xC5 && marker <= 0xC7) ||
                   (marker >= 0xC9 && marker <= 0xCB) ||
                   (marker >= 0xCD && marker <= 0xCF)) {
            if (payloadLen < 6) return false;
            precision = seg[0];
            height = readU16BE(seg + 1);
            width = readU16BE(seg + 3);
            components = seg[5];
            sofMarker = marker;
            foundSof = true;
        }

        pos += segLen;
    }

    // PDF /DCTDecode natively supports 8-bit Baseline (C0), Extended Sequential (C1), Progressive (C2)
    // with 1 (Gray), 3 (RGB/YCbCr), or 4 (CMYK/YCCK) channels.
    if (!foundSof || width == 0 || height == 0 || precision != 8) return false;
    if (sofMarker != 0xC0 && sofMarker != 0xC1 && sofMarker != 0xC2) return false;
    if (components != 1 && components != 3 && components != 4) return false;

    // Verify EOI marker exists near end (trailing padding after FFD9 is harmless if trimmed)
    size_t jpegLen = fileBytes.size();
    bool hasEoi = false;
    for (size_t i = fileBytes.size(); i >= 2; --i) {
        if (fileBytes[i - 2] == 0xFF && fileBytes[i - 1] == 0xD9) {
            hasEoi = true;
            jpegLen = i;
            break;
        }
        if (fileBytes.size() - i > 64) break;
    }
    if (!hasEoi) return false;

    out.kind = PageImage::Kind::JpegDirect;
    out.width = width;
    out.height = height;
    out.orientation = orientation;
    out.colorComponents = components;
    out.adobeInvertCmyk = (components == 4) && (!hasAdobeApp14 || adobeTransform == 0 || adobeTransform == 2);

    double chosenX = (exifDpiX > 0.0) ? exifDpiX : jfifDpiX;
    double chosenY = (exifDpiY > 0.0) ? exifDpiY : jfifDpiY;
    out.dpiX = sanitizeDpi(chosenX > 0.0 ? chosenX : 96.0);
    out.dpiY = sanitizeDpi(chosenY > 0.0 ? chosenY : 96.0);

    out.dataStream.assign(fileBytes.begin(), fileBytes.begin() + jpegLen);
    return true;
}

// Applies PNG Up filter (Predictor 12) before zlib compression for compact lossless encoding.
std::vector<uint8_t> compressWithPngUpPredictor(const uint8_t* pixels, uint32_t width, uint32_t height, int channels) {
    size_t rowBytes = static_cast<size_t>(width) * static_cast<size_t>(channels);
    std::vector<uint8_t> filtered(static_cast<size_t>(height) * (rowBytes + 1));

    const uint8_t* prevRow = nullptr;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* curRow = pixels + static_cast<size_t>(y) * rowBytes;
        uint8_t* dstRow = filtered.data() + static_cast<size_t>(y) * (rowBytes + 1);
        dstRow[0] = 2; // PNG Up filter
        if (prevRow == nullptr) {
            std::memcpy(dstRow + 1, curRow, rowBytes);
        } else {
            for (size_t x = 0; x < rowBytes; ++x) {
                dstRow[1 + x] = static_cast<uint8_t>(curRow[x] - prevRow[x]);
            }
        }
        prevRow = curRow;
    }

    return zlibCompress(filtered.data(), filtered.size());
}

int readWicOrientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(reader.put())) || !reader) {
        return 1;
    }

    const wchar_t* queries[] = {
        L"System.Photo.Orientation",
        L"/app1/ifd/{ushort=274}",
        L"/ifd/{ushort=274}"
    };

    for (const wchar_t* q : queries) {
        PROPVARIANT var;
        PropVariantInit(&var);
        if (SUCCEEDED(reader->GetMetadataByName(q, &var))) {
            int orient = 1;
            if (var.vt == VT_UI2) orient = var.uiVal;
            else if (var.vt == VT_I2) orient = var.iVal;
            else if (var.vt == VT_UI4) orient = static_cast<int>(var.ulVal);
            PropVariantClear(&var);
            if (orient >= 1 && orient <= 8) return orient;
        }
        PropVariantClear(&var);
    }
    return 1;
}

WICBitmapTransformOptions wicTransformFromOrientation(int orientation) {
    switch (orientation) {
        case 2: return WICBitmapTransformFlipHorizontal;
        case 3: return WICBitmapTransformRotate180;
        case 4: return WICBitmapTransformFlipVertical;
        case 5: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate270 | WICBitmapTransformFlipHorizontal);
        case 6: return WICBitmapTransformRotate90;
        case 7: return static_cast<WICBitmapTransformOptions>(WICBitmapTransformRotate90 | WICBitmapTransformFlipHorizontal);
        case 8: return WICBitmapTransformRotate270;
        default: return WICBitmapTransformRotate0;
    }
}

bool isMultiPageTiffExtension(const std::wstring& path) {
    std::wstring ext = std::filesystem::path(path).extension().wstring();
    for (auto& ch : ext) ch = static_cast<wchar_t>(towlower(ch));
    return ext == L".tif" || ext == L".tiff";
}

bool loadViaWic(IWICImagingFactory* factory, const std::wstring& path, std::vector<PageImage>& outPages, std::wstring& err) {
    ComPtr<IWICBitmapDecoder> decoder;
    HRESULT hr = factory->CreateDecoderFromFilename(
        path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, decoder.put());
    if (FAILED(hr) || !decoder) {
        err = L"Failed to decode image: " + std::filesystem::path(path).filename().wstring();
        return false;
    }

    UINT frameCount = 1;
    if (FAILED(decoder->GetFrameCount(&frameCount)) || frameCount == 0) {
        err = L"Image contains no frames: " + std::filesystem::path(path).filename().wstring();
        return false;
    }

    UINT framesToRead = isMultiPageTiffExtension(path) ? frameCount : 1;

    for (UINT fi = 0; fi < framesToRead; ++fi) {
        ComPtr<IWICBitmapFrameDecode> frame;
        if (FAILED(decoder->GetFrame(fi, frame.put())) || !frame) {
            err = L"Failed reading frame from " + std::filesystem::path(path).filename().wstring();
            return false;
        }

        double dpiX = 96.0, dpiY = 96.0;
        frame->GetResolution(&dpiX, &dpiY);
        dpiX = sanitizeDpi(dpiX);
        dpiY = sanitizeDpi(dpiY);

        int orientation = readWicOrientation(frame.get());
        if (orientation >= 5 && orientation <= 8) {
            std::swap(dpiX, dpiY);
        }

        ComPtr<IWICBitmapSource> source;
        if (orientation != 1) {
            ComPtr<IWICBitmapFlipRotator> rotator;
            if (SUCCEEDED(factory->CreateBitmapFlipRotator(rotator.put())) &&
                SUCCEEDED(rotator->Initialize(frame.get(), wicTransformFromOrientation(orientation)))) {
                rotator->QueryInterface(IID_PPV_ARGS(source.put()));
            }
        }
        if (!source) {
            frame->QueryInterface(IID_PPV_ARGS(source.put()));
        }

        ComPtr<IWICFormatConverter> converter;
        if (FAILED(factory->CreateFormatConverter(converter.put())) ||
            FAILED(converter->Initialize(source.get(), GUID_WICPixelFormat32bppBGRA,
                                         WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
            err = L"Unsupported pixel format in " + std::filesystem::path(path).filename().wstring();
            return false;
        }

        UINT w = 0, h = 0;
        if (FAILED(converter->GetSize(&w, &h)) || w == 0 || h == 0) {
            err = L"Invalid image dimensions in " + std::filesystem::path(path).filename().wstring();
            return false;
        }

        size_t stride = static_cast<size_t>(w) * 4;
        std::vector<uint8_t> bgra(static_cast<size_t>(h) * stride);
        if (FAILED(converter->CopyPixels(nullptr, static_cast<UINT>(stride), static_cast<UINT>(bgra.size()), bgra.data()))) {
            err = L"Failed reading pixel buffer from " + std::filesystem::path(path).filename().wstring();
            return false;
        }

        bool hasAlpha = false;
        bool isGray = true;
        size_t pixelCount = static_cast<size_t>(w) * static_cast<size_t>(h);
        for (size_t i = 0; i < pixelCount; ++i) {
            const uint8_t* p = bgra.data() + i * 4;
            if (p[3] < 255) hasAlpha = true;
            if (p[0] != p[1] || p[1] != p[2]) isGray = false;
            if (hasAlpha && !isGray) break;
        }

        PageImage page;
        page.kind = PageImage::Kind::FlatePixels;
        page.width = w;
        page.height = h;
        page.dpiX = dpiX;
        page.dpiY = dpiY;
        page.orientation = 1; // already applied losslessly via WIC rotator

        if (isGray && !hasAlpha) {
            page.colorComponents = 1;
            std::vector<uint8_t> gray(pixelCount);
            for (size_t i = 0; i < pixelCount; ++i) {
                gray[i] = bgra[i * 4 + 2];
            }
            page.dataStream = compressWithPngUpPredictor(gray.data(), w, h, 1);
        } else {
            page.colorComponents = 3;
            std::vector<uint8_t> rgb(pixelCount * 3);
            std::vector<uint8_t> alpha;
            if (hasAlpha) alpha.resize(pixelCount);

            for (size_t i = 0; i < pixelCount; ++i) {
                const uint8_t* p = bgra.data() + i * 4;
                rgb[i * 3 + 0] = p[2];
                rgb[i * 3 + 1] = p[1];
                rgb[i * 3 + 2] = p[0];
                if (hasAlpha) alpha[i] = p[3];
            }
            page.dataStream = compressWithPngUpPredictor(rgb.data(), w, h, 3);
            if (hasAlpha) {
                page.hasAlpha = true;
                page.alphaStream = compressWithPngUpPredictor(alpha.data(), w, h, 1);
            }
        }

        outPages.push_back(std::move(page));
    }

    return true;
}

void computePageGeometry(const PageImage& img, double& pageW, double& pageH, std::string& cmMatrix) {
    double rawW = static_cast<double>(img.width) * 72.0 / img.dpiX;
    double rawH = static_cast<double>(img.height) * 72.0 / img.dpiY;

    // Respect PDF specification max MediaBox coordinate limit (14400 pt = 200 in)
    constexpr double kMaxPt = 14400.0;
    double maxDim = std::max(rawW, rawH);
    if (maxDim > kMaxPt) {
        double scale = kMaxPt / maxDim;
        rawW *= scale;
        rawH *= scale;
    }

    auto fmt = [](double v) {
        return std::format("{:.4f}", v);
    };

    switch (img.orientation) {
        case 2: // Flip H
            pageW = rawW;
            pageH = rawH;
            cmMatrix = std::format("{} 0 0 {} {} 0", fmt(-rawW), fmt(rawH), fmt(rawW));
            break;
        case 3: // Rot 180
            pageW = rawW;
            pageH = rawH;
            cmMatrix = std::format("{} 0 0 {} {} {}", fmt(-rawW), fmt(-rawH), fmt(rawW), fmt(rawH));
            break;
        case 4: // Flip V
            pageW = rawW;
            pageH = rawH;
            cmMatrix = std::format("{} 0 0 {} 0 {}", fmt(rawW), fmt(-rawH), fmt(rawH));
            break;
        case 5: // Transpose (Flip H + Rot 270 CW)
            pageW = rawH;
            pageH = rawW;
            cmMatrix = std::format("0 {} {} 0 {} {}", fmt(-rawW), fmt(-rawH), fmt(rawH), fmt(rawW));
            break;
        case 6: // Rot 90 CW
            pageW = rawH;
            pageH = rawW;
            cmMatrix = std::format("0 {} {} 0 0 {}", fmt(-rawW), fmt(rawH), fmt(rawW));
            break;
        case 7: // Transverse (Flip H + Rot 90 CW)
            pageW = rawH;
            pageH = rawW;
            cmMatrix = std::format("0 {} {} 0 0 0", fmt(rawW), fmt(rawH));
            break;
        case 8: // Rot 270 CW (90 CCW)
            pageW = rawH;
            pageH = rawW;
            cmMatrix = std::format("0 {} {} 0 {} 0", fmt(rawW), fmt(-rawH), fmt(rawH));
            break;
        default: // 1: Normal
            pageW = rawW;
            pageH = rawH;
            cmMatrix = std::format("{} 0 0 {} 0 0", fmt(rawW), fmt(rawH));
            break;
    }
}

bool writePdfDocument(const std::wstring& tempPath, const std::vector<PageImage>& pages, std::wstring& err) {
    HANDLE hFile = CreateFileW(tempPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                               FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hFile == INVALID_HANDLE_VALUE) {
        err = L"Unable to create output PDF file in target folder.";
        return false;
    }

    uint64_t offset = 0;
    auto writeStr = [&](const std::string& s) -> bool {
        if (!writeAllBytes(hFile, s.data(), s.size())) return false;
        offset += s.size();
        return true;
    };
    auto writeVec = [&](const std::vector<uint8_t>& v) -> bool {
        if (!writeAllBytes(hFile, v.data(), v.size())) return false;
        offset += v.size();
        return true;
    };

    // Object layout:
    // 1: Catalog
    // 2: Pages
    // For each page i:
    //   imageObjId
    //   optional smaskObjId
    //   contentObjId
    //   pageObjId
    std::vector<uint64_t> objOffsets;
    objOffsets.push_back(0); // 0-th free object

    auto beginObj = [&](size_t id) {
        if (objOffsets.size() <= id) objOffsets.resize(id + 1, 0);
        objOffsets[id] = offset;
    };

    if (!writeStr("%PDF-1.4\n%\xE2\xE3\xCF\xD3\n")) {
        CloseHandle(hFile);
        return false;
    }

    // Reserve IDs 1 and 2, assign sequentially from 3
    size_t nextId = 3;
    struct PageObjIds {
        size_t imgId = 0;
        size_t smaskId = 0;
        size_t contentId = 0;
        size_t pageId = 0;
    };
    std::vector<PageObjIds> pids(pages.size());
    for (size_t i = 0; i < pages.size(); ++i) {
        pids[i].imgId = nextId++;
        if (pages[i].hasAlpha) {
            pids[i].smaskId = nextId++;
        }
        pids[i].contentId = nextId++;
        pids[i].pageId = nextId++;
    }
    objOffsets.resize(nextId, 0);

    // 1: Catalog
    beginObj(1);
    if (!writeStr("1 0 obj\n<< /Type /Catalog /Pages 2 0 R >>\nendobj\n")) {
        CloseHandle(hFile);
        return false;
    }

    // 2: Pages
    std::string kids = "[";
    for (size_t i = 0; i < pages.size(); ++i) {
        if (i > 0) kids += ' ';
        kids += std::format("{} 0 R", pids[i].pageId);
    }
    kids += "]";
    beginObj(2);
    if (!writeStr(std::format("2 0 obj\n<< /Type /Pages /Kids {} /Count {} >>\nendobj\n", kids, pages.size()))) {
        CloseHandle(hFile);
        return false;
    }

    // Per-page objects
    for (size_t i = 0; i < pages.size(); ++i) {
        const PageImage& img = pages[i];
        const PageObjIds& ids = pids[i];

        const char* csName = "/DeviceRGB";
        if (img.colorComponents == 1) csName = "/DeviceGray";
        else if (img.colorComponents == 4) csName = "/DeviceCMYK";

        // Image XObject
        beginObj(ids.imgId);
        std::string imgDict = std::format(
            "{} 0 obj\n<< /Type /XObject /Subtype /Image /Width {} /Height {} /ColorSpace {} /BitsPerComponent 8",
            ids.imgId, img.width, img.height, csName);

        if (img.kind == PageImage::Kind::JpegDirect) {
            imgDict += " /Filter /DCTDecode";
            if (img.adobeInvertCmyk) {
                imgDict += " /Decode [1 0 1 0 1 0 1 0]";
            }
        } else {
            imgDict += std::format(
                " /Filter /FlateDecode /DecodeParms << /Predictor 12 /Colors {} /BitsPerComponent 8 /Columns {} >>",
                img.colorComponents, img.width);
            if (img.hasAlpha) {
                imgDict += std::format(" /SMask {} 0 R", ids.smaskId);
            }
        }
        imgDict += std::format(" /Length {} >>\nstream\n", img.dataStream.size());

        if (!writeStr(imgDict) || !writeVec(img.dataStream) || !writeStr("\nendstream\nendobj\n")) {
            CloseHandle(hFile);
            return false;
        }

        // Optional SMask XObject
        if (img.hasAlpha) {
            beginObj(ids.smaskId);
            std::string smaskDict = std::format(
                "{} 0 obj\n<< /Type /XObject /Subtype /Image /Width {} /Height {} /ColorSpace /DeviceGray /BitsPerComponent 8 "
                "/Filter /FlateDecode /DecodeParms << /Predictor 12 /Colors 1 /BitsPerComponent 8 /Columns {} >> /Length {} >>\nstream\n",
                ids.smaskId, img.width, img.height, img.width, img.alphaStream.size());
            if (!writeStr(smaskDict) || !writeVec(img.alphaStream) || !writeStr("\nendstream\nendobj\n")) {
                CloseHandle(hFile);
                return false;
            }
        }

        // Page geometry & Content stream
        double pageW = 0.0, pageH = 0.0;
        std::string cmMatrix;
        computePageGeometry(img, pageW, pageH, cmMatrix);
        std::string content = std::format("q\n{} cm\n/Im1 Do\nQ\n", cmMatrix);

        beginObj(ids.contentId);
        std::string contentObj = std::format(
            "{} 0 obj\n<< /Length {} >>\nstream\n{}endstream\nendobj\n",
            ids.contentId, content.size(), content);
        if (!writeStr(contentObj)) {
            CloseHandle(hFile);
            return false;
        }

        // Page object
        beginObj(ids.pageId);
        std::string pageObj = std::format(
            "{} 0 obj\n<< /Type /Page /Parent 2 0 R /MediaBox [0 0 {:.4f} {:.4f}] "
            "/Resources << /XObject << /Im1 {} 0 R >> >> /Contents {} 0 R >>\nendobj\n",
            ids.pageId, pageW, pageH, ids.imgId, ids.contentId);
        if (!writeStr(pageObj)) {
            CloseHandle(hFile);
            return false;
        }
    }

    // XRef table
    uint64_t xrefOffset = offset;
    if (!writeStr(std::format("xref\n0 {}\n", nextId))) {
        CloseHandle(hFile);
        return false;
    }
    if (!writeStr("0000000000 65535 f \r\n")) {
        CloseHandle(hFile);
        return false;
    }
    for (size_t id = 1; id < nextId; ++id) {
        if (!writeStr(std::format("{:010} 00000 n \r\n", objOffsets[id]))) {
            CloseHandle(hFile);
            return false;
        }
    }

    if (!writeStr(std::format("trailer\n<< /Size {} /Root 1 0 R >>\nstartxref\n{}\n%%EOF\n", nextId, xrefOffset))) {
        CloseHandle(hFile);
        return false;
    }

    FlushFileBuffers(hFile);
    CloseHandle(hFile);
    return true;
}

} // namespace

void sortImagePathsAlphabetically(std::vector<std::wstring>& paths) {
    std::sort(paths.begin(), paths.end(), [](const std::wstring& a, const std::wstring& b) {
        const wchar_t* nameA = PathFindFileNameW(a.c_str());
        const wchar_t* nameB = PathFindFileNameW(b.c_str());
        int cmp = StrCmpLogicalW(nameA, nameB);
        if (cmp != 0) return cmp < 0;
        cmp = StrCmpLogicalW(a.c_str(), b.c_str());
        if (cmp != 0) return cmp < 0;
        return CompareStringOrdinal(a.c_str(), -1, b.c_str(), -1, FALSE) == CSTR_LESS_THAN;
    });
}

std::wstring buildUniqueOutputPdfPath(const std::vector<std::wstring>& sortedPaths) {
    if (sortedPaths.empty()) return L"";

    std::filesystem::path first(sortedPaths.front());
    std::filesystem::path dir = first.parent_path();
    if (dir.empty()) {
        wchar_t cwd[MAX_PATH]{};
        GetCurrentDirectoryW(MAX_PATH, cwd);
        dir = cwd;
    }

    std::wstring stem = first.stem().wstring();
    if (stem.empty()) stem = L"combined";

    std::filesystem::path candidate = dir / (stem + L".pdf");
    if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
        return candidate.wstring();
    }

    for (int idx = 1; idx < 10000; ++idx) {
        candidate = dir / std::format(L"{} ({}).pdf", stem, idx);
        if (GetFileAttributesW(candidate.c_str()) == INVALID_FILE_ATTRIBUTES) {
            return candidate.wstring();
        }
    }

    return (dir / std::format(L"{}_{}.pdf", stem, GetTickCount64())).wstring();
}

CombineResult combineImagesToPdf(std::vector<std::wstring> imagePaths) {
    CombineResult result;

    // Deduplicate and filter existing regular files
    std::vector<std::wstring> validPaths;
    validPaths.reserve(imagePaths.size());
    for (const auto& p : imagePaths) {
        if (p.empty()) continue;
        DWORD attrs = GetFileAttributesW(p.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) {
            validPaths.push_back(p);
        }
    }

    if (validPaths.empty()) {
        result.errorMessage = L"No valid image files were provided.";
        return result;
    }

    sortImagePathsAlphabetically(validPaths);
    validPaths.erase(std::unique(validPaths.begin(), validPaths.end()), validPaths.end());

    result.inputFileCount = static_cast<int>(validPaths.size());

    // Ensure COM is initialized on worker thread for WIC
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool shouldUninit = SUCCEEDED(comHr);

    ComPtr<IWICImagingFactory> wicFactory;
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                  IID_PPV_ARGS(wicFactory.put()));
    if (FAILED(hr) || !wicFactory) {
        if (shouldUninit) CoUninitialize();
        result.errorMessage = L"Failed to initialize Windows Imaging Component.";
        return result;
    }

    std::vector<PageImage> pages;
    pages.reserve(validPaths.size());

    for (const auto& path : validPaths) {
        std::vector<uint8_t> rawBytes;
        PageImage jpegPage;
        if (readFileBytes(path, rawBytes) && tryLoadJpegDirect(rawBytes, jpegPage)) {
            pages.push_back(std::move(jpegPage));
            continue;
        }

        std::wstring err;
        if (!loadViaWic(wicFactory.get(), path, pages, err)) {
            if (shouldUninit) CoUninitialize();
            result.errorMessage = err;
            return result;
        }
    }

    wicFactory.reset();
    if (shouldUninit) CoUninitialize();

    if (pages.empty()) {
        result.errorMessage = L"No decodable image pages found.";
        return result;
    }

    std::wstring finalPath = buildUniqueOutputPdfPath(validPaths);
    std::filesystem::path finalFsPath(finalPath);
    std::filesystem::path dir = finalFsPath.parent_path();
    std::wstring tempPath = (dir / std::format(L"~rc2pdf_{}_{}.tmp", GetCurrentProcessId(), GetTickCount64())).wstring();

    std::wstring writeErr;
    if (!writePdfDocument(tempPath, pages, writeErr)) {
        DeleteFileW(tempPath.c_str());
        result.errorMessage = writeErr;
        return result;
    }

    if (!MoveFileExW(tempPath.c_str(), finalPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
        // Retry once in case another file grabbed the name concurrently
        finalPath = buildUniqueOutputPdfPath(validPaths);
        if (!MoveFileExW(tempPath.c_str(), finalPath.c_str(), MOVEFILE_WRITE_THROUGH)) {
            DeleteFileW(tempPath.c_str());
            result.errorMessage = L"Failed to save the final PDF file.";
            return result;
        }
    }

    result.success = true;
    result.outputPdfPath = finalPath;
    result.outputFileName = std::filesystem::path(finalPath).filename().wstring();
    result.pageCount = static_cast<int>(pages.size());
    return result;
}

} // namespace rc2pdf
