#pragma once

#include <Windows.h>
#include <dwmapi.h>
#include <array>
#include <cstddef>

namespace winrings
{
    // Pooled DWM live thumbnail manager.
    // Reuses hidden 1x1 tool HWNDs across hover transitions (eliminating CreateWindowExW/DestroyWindow
    // stalls), while immediately unregistering HTHUMBNAIL + hiding on HideCard/HideAll so zero DWM
    // thumbnail compositing runs in the background when not hovering.
    class DwmThumbPool
    {
    public:
        static constexpr size_t kPoolSize = 9;

        DwmThumbPool() = default;
        ~DwmThumbPool();

        DwmThumbPool(const DwmThumbPool&) = delete;
        DwmThumbPool& operator=(const DwmThumbPool&) = delete;

        bool Initialize(HINSTANCE instance, HWND ownerHwnd);
        void Prewarm(size_t count = 3);
        void Shutdown();

        // Attempts to display a live DWM thumbnail strictly inside the given viewport rect.
        // Returns true ONLY when DwmRegisterThumbnail + DwmQueryThumbnailSourceSize +
        // DwmUpdateThumbnailProperties all succeed with a usable source surface.
        // On failure (or cloaked/unrenderable window), destroys the preview HWND and returns false.
        bool ShowCard(
            size_t slotIndex,
            HWND sourceHwnd,
            int screenLeftPx,
            int screenTopPx,
            int widthPx,
            int heightPx,
            COLORREF backdropColor,
            BYTE opacity = 255,
            bool bringToTop = false);

        void HideCard(size_t slotIndex);
        void HideAll();
        size_t ActiveCount() const noexcept;

    private:
        struct CardSlot
        {
            HWND cardHwnd = nullptr;
            HWND sourceHwnd = nullptr;
            HTHUMBNAIL thumb = nullptr;
            COLORREF backdropColor = RGB(24, 24, 27);
            int leftPx = 0;
            int topPx = 0;
            int widthPx = 0;
            int heightPx = 0;
            int fitLeft = 0;
            int fitTop = 0;
            int fitRight = 0;
            int fitBottom = 0;
            BYTE opacity = 255;
            bool visible = false;
        };

        static LRESULT CALLBACK CardWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
        bool EnsureCardCreated(size_t slotIndex);

        HINSTANCE m_instance = nullptr;
        HWND m_ownerHwnd = nullptr;
        bool m_classRegistered = false;
        std::array<CardSlot, kPoolSize> m_cards{};
    };
} // namespace winrings
