#pragma once
#include "common.h"
#include <gdiplus.h>

namespace km {
class MouseTrail {
    HWND overlay = nullptr;
    HDC memory = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ savedBitmap = nullptr;
    BYTE* pixels = nullptr;
    ULONG_PTR gdiplus = 0;
    RECT area{};
    POINT previous{};
    size_t count = 0;

    void Allocate(RECT bounds) {
        area = bounds;
        Gdiplus::GdiplusStartupInput init;
        if (!gdiplus && Gdiplus::GdiplusStartup(&gdiplus, &init, nullptr) != Gdiplus::Ok)
            throw std::runtime_error("无法初始化鼠标轨迹绘制");
        const auto width = area.right - area.left;
        const auto height = area.bottom - area.top;
        if (width <= 0 || height <= 0 || static_cast<long long>(width) * height > 40'000'000)
            throw std::runtime_error("鼠标轨迹覆盖区域过大");
        BITMAPINFO info{};
        info.bmiHeader.biSize = sizeof(info.bmiHeader);
        info.bmiHeader.biWidth = width;
        info.bmiHeader.biHeight = -height;
        info.bmiHeader.biPlanes = 1;
        info.bmiHeader.biBitCount = 32;
        info.bmiHeader.biCompression = BI_RGB;
        memory = CreateCompatibleDC(nullptr);
        void* data = nullptr;
        if (memory) dib = CreateDIBSection(memory, &info, DIB_RGB_COLORS, &data, nullptr, 0);
        if (!dib) throw std::runtime_error("无法创建鼠标轨迹画布");
        pixels = static_cast<BYTE*>(data);
        savedBitmap = SelectObject(memory, dib);
        ZeroMemory(pixels, static_cast<size_t>(width) * height * 4);
    }

    RECT Paint(const Json& points) {
        if (!points.is_array() || points.size() > 60000 - count)
            throw std::runtime_error("鼠标轨迹点数量无效");
        const int width = area.right - area.left, height = area.bottom - area.top;
        Gdiplus::Bitmap image(width, height, width * 4, PixelFormat32bppPARGB, pixels);
        Gdiplus::Graphics canvas(&image);
        canvas.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::Pen line(Gdiplus::Color(255, 12, 132, 92), 4.0f);
        line.SetStartCap(Gdiplus::LineCapRound);
        line.SetEndCap(Gdiplus::LineCapRound);
        Gdiplus::SolidBrush dot(Gdiplus::Color(255, 12, 132, 92));
        Gdiplus::Pen click(Gdiplus::Color(255, 255, 155, 36), 3.0f);
        auto local = [&](POINT p) {
            return Gdiplus::PointF(static_cast<float>(static_cast<double>(p.x) - area.left),
                static_cast<float>(static_cast<double>(p.y) - area.top));
        };
        RECT dirty{};
        auto include = [&](POINT a, POINT b) {
            constexpr long long pad = 10;
            const RECT updated{
                static_cast<LONG>(std::clamp<long long>(std::min(a.x,b.x) - static_cast<long long>(area.left) - pad, 0, width)),
                static_cast<LONG>(std::clamp<long long>(std::min(a.y,b.y) - static_cast<long long>(area.top) - pad, 0, height)),
                static_cast<LONG>(std::clamp<long long>(std::max(a.x,b.x) - static_cast<long long>(area.left) + pad + 1, 0, width)),
                static_cast<LONG>(std::clamp<long long>(std::max(a.y,b.y) - static_cast<long long>(area.top) + pad + 1, 0, height))};
            UnionRect(&dirty, &dirty, &updated);
        };
        for (const auto& item : points) {
            const POINT point{RecordingNumber(item, "x"), RecordingNumber(item, "y")};
            const auto p = local(point);
            if (count == 0) {
                canvas.FillEllipse(&dot, p.X - 2, p.Y - 2, 4.0f, 4.0f);
                include(point, point);
            } else if (point.x != previous.x || point.y != previous.y) {
                canvas.DrawLine(&line, local(previous), p);
                include(previous, point);
            }
            if (item.value("click", false)) {
                canvas.DrawEllipse(&click, p.X - 7, p.Y - 7, 14.0f, 14.0f);
                include(point, point);
            }
            previous = point;
            ++count;
        }
        canvas.Flush(Gdiplus::FlushIntentionSync);
        return dirty;
    }

public:
    MouseTrail() = default;
    MouseTrail(const MouseTrail&) = delete;
    MouseTrail& operator=(const MouseTrail&) = delete;
    ~MouseTrail() {
        Clear();
        if (gdiplus) Gdiplus::GdiplusShutdown(gdiplus);
    }

    void Clear() {
        if (overlay) DestroyWindow(overlay);
        if (savedBitmap) SelectObject(memory, savedBitmap);
        if (dib) DeleteObject(dib);
        if (memory) DeleteDC(memory);
        overlay = nullptr;
        memory = nullptr;
        dib = nullptr;
        savedBitmap = nullptr;
        pixels = nullptr;
        count = 0;
    }

    void Begin(HWND owner, const Json& bounds) {
        Clear();
        using Coordinate = long long;
        const Coordinate x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const Coordinate right = x + GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const Coordinate bottom = y + GetSystemMetrics(SM_CYVIRTUALSCREEN);
        const RECT clipped{
            static_cast<LONG>(std::clamp<Coordinate>(static_cast<Coordinate>(RecordingNumber(bounds, "left")) - 12, x, right)),
            static_cast<LONG>(std::clamp<Coordinate>(static_cast<Coordinate>(RecordingNumber(bounds, "top")) - 12, y, bottom)),
            static_cast<LONG>(std::clamp<Coordinate>(static_cast<Coordinate>(RecordingNumber(bounds, "right")) + 13, x, right)),
            static_cast<LONG>(std::clamp<Coordinate>(static_cast<Coordinate>(RecordingNumber(bounds, "bottom")) + 13, y, bottom))
        };
        if (IsRectEmpty(&clipped)) return; // 录制来自当前已断开的显示器。
        Allocate(clipped);
        overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
            L"STATIC", L"", WS_POPUP, clipped.left, clipped.top, clipped.right - clipped.left,
            clipped.bottom - clipped.top, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
        if (!overlay) throw std::runtime_error("无法创建屏幕鼠标轨迹覆盖层");
    }

    void Draw(const Json& points, bool replace) {
        if (!overlay) return;
        POINT origin{area.left, area.top}, source{};
        SIZE dimensions{area.right - area.left, area.bottom - area.top};
        const bool visible = IsWindowVisible(overlay) != FALSE;
        if (replace) {
            ZeroMemory(pixels, static_cast<size_t>(dimensions.cx) * dimensions.cy * 4);
            count = 0;
        }
        const RECT dirty = Paint(points);
        if (visible && !replace && IsRectEmpty(&dirty)) return;

        // 保留已显示的整条轨迹，仅提交此次新增的区域。
        BLENDFUNCTION blend{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UPDATELAYEREDWINDOWINFO update{};
        update.cbSize = sizeof(update);
        update.pptDst = &origin;
        update.psize = &dimensions;
        update.hdcSrc = memory;
        update.pptSrc = &source;
        update.pblend = &blend;
        update.dwFlags = ULW_ALPHA;
        if (visible && !replace) update.prcDirty = &dirty;
        if (!UpdateLayeredWindowIndirect(overlay, &update)) {
            // 个别显卡或远程桌面可能不支持局部更新，仍可用原先的整层更新。
            if (!UpdateLayeredWindow(overlay, nullptr, &origin, &dimensions, memory, &source, 0, &blend, ULW_ALPHA))
                throw std::runtime_error("无法更新屏幕鼠标轨迹覆盖层");
        }
        if (!visible) ShowWindow(overlay, SW_SHOWNOACTIVATE);
    }

    static bool CheckPixels() {
        MouseTrail trail;
        trail.Allocate({-500, 700, -460, 740});
        auto point = [](int x, int y) { return Json{{"x", x}, {"y", y}}; };
        trail.Paint(Json::array({point(-492, 708), point(-480, 708)}));
        trail.Paint(Json::array({point(-480, 722), point(-468, 722)}));
        auto alpha = [&](int x, int y) { return trail.pixels[(y * 40 + x) * 4 + 3]; };
        for (int x = 8; x <= 20; ++x) if (!alpha(x, 8)) return false;
        for (int y = 8; y <= 22; ++y) if (!alpha(20, y)) return false;
        for (int x = 20; x <= 32; ++x) if (!alpha(x, 22)) return false;
        return alpha(0, 0) == 0;
    }
};
}
