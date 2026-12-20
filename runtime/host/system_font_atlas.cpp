#include "system_font_atlas.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstring>

namespace mojorecomp::host {

bool BuildSystemFontAtlas(uint32_t atlasWidth, uint32_t atlasHeight,
                          uint32_t firstGlyph, uint32_t glyphCount,
                          uint32_t columns, uint32_t cellSize,
                          int fontHeight, SystemFontAtlas& atlas) noexcept
{
    atlas = {};
    if (!atlasWidth || !atlasHeight || !glyphCount || !columns || cellSize < 8u)
        return false;

    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc)
        return false;

    BITMAPINFO bitmapInfo{};
    bitmapInfo.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bitmapInfo.bmiHeader.biWidth = static_cast<LONG>(atlasWidth);
    bitmapInfo.bmiHeader.biHeight = -static_cast<LONG>(atlasHeight);
    bitmapInfo.bmiHeader.biPlanes = 1;
    bitmapInfo.bmiHeader.biBitCount = 32;
    bitmapInfo.bmiHeader.biCompression = BI_RGB;
    void* dibBits = nullptr;
    HBITMAP bitmap = CreateDIBSection(dc, &bitmapInfo, DIB_RGB_COLORS,
                                      &dibBits, nullptr, 0);
    if (!bitmap || !dibBits)
    {
        if (bitmap)
            DeleteObject(bitmap);
        DeleteDC(dc);
        return false;
    }

    HFONT createdFont = CreateFontW(
        fontHeight, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    HFONT font = createdFont
        ? createdFont
        : static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
    const HGDIOBJ oldBitmap = SelectObject(dc, bitmap);
    const HGDIOBJ oldFont = SelectObject(dc, font);
    std::memset(dibBits, 0, size_t(atlasWidth) * atlasHeight * 4u);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    SetTextAlign(dc, TA_LEFT | TA_TOP | TA_NOUPDATECP);

    atlas.advances.resize(glyphCount);
    TEXTMETRICW metrics{};
    GetTextMetricsW(dc, &metrics);
    const int textY = std::max(0, (int(cellSize) - int(metrics.tmHeight)) / 2);
    for (uint32_t i = 0; i < glyphCount; ++i)
    {
        const wchar_t ch = static_cast<wchar_t>(firstGlyph + i);
        const uint32_t cellX = (i % columns) * cellSize;
        const uint32_t cellY = (i / columns) * cellSize;
        SIZE extent{};
        if (!GetTextExtentPoint32W(dc, &ch, 1, &extent))
            extent.cx = 10;
        atlas.advances[i] = float(std::clamp<LONG>(
            extent.cx, 4, LONG(cellSize - 4u)));
        if (ch != L' ')
            TextOutW(dc, int(cellX) + 2, int(cellY) + textY, &ch, 1);
    }

    atlas.alpha.resize(size_t(atlasWidth) * atlasHeight);
    const auto* bgra = static_cast<const uint8_t*>(dibBits);
    for (size_t i = 0; i < atlas.alpha.size(); ++i)
    {
        const uint8_t b = bgra[i * 4u + 0u];
        const uint8_t g = bgra[i * 4u + 1u];
        const uint8_t r = bgra[i * 4u + 2u];
        atlas.alpha[i] = std::max({r, g, b});
    }

    SelectObject(dc, oldFont);
    SelectObject(dc, oldBitmap);
    if (createdFont)
        DeleteObject(createdFont);
    DeleteObject(bitmap);
    DeleteDC(dc);
    return true;
}

} // namespace mojorecomp::host

#else

#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <string>

namespace mojorecomp::host {
namespace {

bool OpenSystemFont(FT_Library library, FT_Face& face)
{
    std::array<const char*, 6> candidates{
        std::getenv("MOJORECOMP_FONT_FILE"),
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation2/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    };
    for (const char* path : candidates)
    {
        if (path && *path && FT_New_Face(library, path, 0, &face) == 0)
            return true;
    }
    return false;
}

uint8_t GlyphCoverage(const FT_Bitmap& bitmap, uint32_t x, uint32_t y)
{
    const int pitch = bitmap.pitch;
    const uint8_t* row = pitch >= 0
        ? bitmap.buffer + size_t(y) * size_t(pitch)
        : bitmap.buffer + size_t(bitmap.rows - 1u - y) * size_t(-pitch);
    if (bitmap.pixel_mode == FT_PIXEL_MODE_MONO)
        return (row[x >> 3] & (0x80u >> (x & 7u))) ? 255u : 0u;
    if (bitmap.pixel_mode == FT_PIXEL_MODE_GRAY)
    {
        const uint32_t levels = bitmap.num_grays > 1 ? bitmap.num_grays - 1u : 255u;
        return static_cast<uint8_t>(std::min<uint32_t>(255u,
            (uint32_t(row[x]) * 255u + levels / 2u) / levels));
    }
    return 0;
}

} // namespace

bool BuildSystemFontAtlas(uint32_t atlasWidth, uint32_t atlasHeight,
                          uint32_t firstGlyph, uint32_t glyphCount,
                          uint32_t columns, uint32_t cellSize,
                          int fontHeight, SystemFontAtlas& atlas) noexcept
{
    atlas = {};
    if (!atlasWidth || !atlasHeight || !glyphCount || !columns || cellSize < 8u ||
        size_t(atlasWidth) > SIZE_MAX / size_t(atlasHeight))
        return false;

    FT_Library library = nullptr;
    if (FT_Init_FreeType(&library) != 0)
        return false;
    FT_Face face = nullptr;
    if (!OpenSystemFont(library, face))
    {
        FT_Done_FreeType(library);
        return false;
    }

    const int pixelHeight = std::max(1, std::abs(fontHeight));
    if (FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(pixelHeight)) != 0)
    {
        FT_Done_Face(face);
        FT_Done_FreeType(library);
        return false;
    }

    atlas.alpha.assign(size_t(atlasWidth) * size_t(atlasHeight), 0);
    atlas.advances.resize(glyphCount);
    const int lineHeight = static_cast<int>(face->size->metrics.height >> 6);
    const int ascender = static_cast<int>(face->size->metrics.ascender >> 6);
    const int textTop = std::max(0, (static_cast<int>(cellSize) - lineHeight) / 2);

    for (uint32_t i = 0; i < glyphCount; ++i)
    {
        const uint32_t glyph = firstGlyph + i;
        const uint32_t cellX = (i % columns) * cellSize;
        const uint32_t cellY = (i / columns) * cellSize;
        if (FT_Load_Char(face, static_cast<FT_ULong>(glyph), FT_LOAD_RENDER) != 0)
        {
            atlas.advances[i] = 10.0f;
            continue;
        }

        const FT_GlyphSlot slot = face->glyph;
        const int advance = static_cast<int>(slot->advance.x >> 6);
        atlas.advances[i] = static_cast<float>(std::clamp(
            advance, 4, static_cast<int>(cellSize - 4u)));
        if (glyph == static_cast<uint32_t>(' '))
            continue;

        const int left = static_cast<int>(cellX) + 2 + slot->bitmap_left;
        const int top = static_cast<int>(cellY) + textTop + ascender - slot->bitmap_top;
        for (uint32_t y = 0; y < slot->bitmap.rows; ++y)
        {
            const int targetY = top + static_cast<int>(y);
            if (targetY < 0 || targetY >= static_cast<int>(atlasHeight))
                continue;
            for (uint32_t x = 0; x < slot->bitmap.width; ++x)
            {
                const int targetX = left + static_cast<int>(x);
                if (targetX < 0 || targetX >= static_cast<int>(atlasWidth))
                    continue;
                const size_t target = size_t(targetY) * atlasWidth + size_t(targetX);
                atlas.alpha[target] = std::max(
                    atlas.alpha[target], GlyphCoverage(slot->bitmap, x, y));
            }
        }
    }

    FT_Done_Face(face);
    FT_Done_FreeType(library);
    return true;
}

} // namespace mojorecomp::host

#endif
