/*  OpenFIRE Scope Daemon: video from the PC to the OpenFIRE scopes.
    Copyright (C) 2026  Alessandro Satanassi, Team OpenFIRE

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 3 of the License, or
    (at your option) any later version.

    This program is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with this program.  If not, see <https://www.gnu.org/licenses/>.
*/

#include "capture/WindowCapture.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <inspectable.h>

#include <QCoreApplication>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <iterator>
#include <string>
#include <vector>

#include "capture/CaptureGeometry.h"

namespace {
constexpr int Side = CaptureGeometry::Side;
constexpr int PixelFormatBgra8 = 87;      // EN: DirectXPixelFormat::B8G8R8A8UIntNormalized / IT: idem
constexpr INT32 PoolBuffers = 2;
constexpr DWORD ExtendedFrameBounds = 9;  // DWMWA_EXTENDED_FRAME_BOUNDS
#ifndef LOAD_LIBRARY_SEARCH_SYSTEM32
#define LOAD_LIBRARY_SEARCH_SYSTEM32 0x00000800
#endif

QString hex(HRESULT hr)
{
    return QStringLiteral("0x%1").arg(quint32(hr), 8, 16, QLatin1Char('0'));
}

// EN: minimal COM reference / IT: riferimento COM minimo
template <class T>
class Com
{
public:
    Com() = default;
    ~Com() { reset(); }
    Com(const Com &) = delete;
    Com &operator=(const Com &) = delete;
    T *get() const { return m_p; }
    T *operator->() const { return m_p; }
    T **put() { reset(); return &m_p; }
    void **putVoid() { return reinterpret_cast<void **>(put()); }
    explicit operator bool() const { return m_p != nullptr; }
    T *detach() { T *p = m_p; m_p = nullptr; return p; }
    void attach(T *p) { reset(); m_p = p; }
    void reset()
    {
        if (m_p) {
            m_p->Release();
            m_p = nullptr;
        }
    }

private:
    T *m_p = nullptr;
};

// EN: The few WinRT ABI types of Windows.Graphics.Capture this file needs, declared here so that MSVC and
//     MinGW build the same code without C++/WinRT. Methods in the order of the Windows SDK IDL (vtable).
// IT: I pochi tipi ABI WinRT di Windows.Graphics.Capture che servono a questo file, dichiarati qui cosi' MSVC e
//     MinGW compilano lo stesso codice senza C++/WinRT. Metodi nell'ordine dell'IDL del Windows SDK (vtable).
struct SizeInt32 {
    INT32 Width;
    INT32 Height;
};
struct TimeSpan {
    INT64 Duration;
};
struct EventToken {
    INT64 Value;
};

const GUID IID_ItemInterop  = { 0x3628e81b, 0x3cac, 0x4c60, { 0xb7, 0xf4, 0x23, 0xce, 0x0e, 0x0c, 0x33, 0x56 } };
const GUID IID_Item         = { 0x79c3f95b, 0x31f7, 0x4ec2, { 0xa4, 0x64, 0x63, 0x2e, 0xf5, 0xd3, 0x07, 0x60 } };
const GUID IID_PoolStatics2 = { 0x589b103f, 0x6bbc, 0x5df5, { 0xa9, 0x91, 0x02, 0xe2, 0x8b, 0x3b, 0x66, 0xd5 } };
const GUID IID_Session2     = { 0x2c39ae40, 0x7d2e, 0x5044, { 0x80, 0x4e, 0x8b, 0x67, 0x99, 0xd4, 0xcf, 0x9e } };
const GUID IID_Session3     = { 0xf2cdd966, 0x22ae, 0x5ea1, { 0x95, 0x96, 0x3a, 0x28, 0x93, 0x44, 0xc3, 0xbe } };
const GUID IID_DxgiAccess   = { 0xa9b3d012, 0x3df2, 0x4ee3, { 0xb8, 0xd1, 0x86, 0x95, 0xf4, 0x57, 0xd3, 0xc1 } };
const GUID IID_RtDevice     = { 0xa37624ab, 0x8d5f, 0x4650, { 0x9d, 0x3e, 0x9e, 0xae, 0x3d, 0x9b, 0xc6, 0x70 } };
const GUID IID_Closable     = { 0x30d5a829, 0x7fa4, 0x4026, { 0x83, 0xbb, 0xd7, 0x5b, 0xae, 0x4e, 0xa9, 0x9e } };

// Windows.Graphics.DirectX.Direct3D11.IDirect3DDevice
struct IRtDevice : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Trim() = 0;
};
// Windows.Graphics.DirectX.Direct3D11.IDirect3DDxgiInterfaceAccess
struct IDxgiAccess : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetInterface(REFIID iid, void **p) = 0;
};
// Windows.Graphics.Capture.IGraphicsCaptureItem
struct ICaptureItem : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_DisplayName(HSTRING *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_Size(SizeInt32 *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_Closed(IUnknown *handler, EventToken *token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_Closed(EventToken token) = 0;
};
// IGraphicsCaptureItemInterop
struct ICaptureItemInterop : IUnknown {
    virtual HRESULT STDMETHODCALLTYPE CreateForWindow(HWND window, REFIID iid, void **result) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateForMonitor(HMONITOR monitor, REFIID iid, void **result) = 0;
};
// Windows.Graphics.Capture.IDirect3D11CaptureFrame
struct ICaptureFrame : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_Surface(IInspectable **value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_SystemRelativeTime(TimeSpan *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_ContentSize(SizeInt32 *value) = 0;
};
// Windows.Graphics.Capture.IGraphicsCaptureSession, 2 and 3
struct ICaptureSession : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE StartCapture() = 0;
};
struct ICaptureSession2 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_IsCursorCaptureEnabled(unsigned char *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_IsCursorCaptureEnabled(unsigned char value) = 0;
};
struct ICaptureSession3 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE get_IsBorderRequired(unsigned char *value) = 0;
    virtual HRESULT STDMETHODCALLTYPE put_IsBorderRequired(unsigned char value) = 0;
};
// Windows.Graphics.Capture.IDirect3D11CaptureFramePool
struct ICapturePool : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Recreate(IRtDevice *device, int pixelFormat, INT32 buffers, SizeInt32 size) = 0;
    virtual HRESULT STDMETHODCALLTYPE TryGetNextFrame(ICaptureFrame **result) = 0;
    virtual HRESULT STDMETHODCALLTYPE add_FrameArrived(IUnknown *handler, EventToken *token) = 0;
    virtual HRESULT STDMETHODCALLTYPE remove_FrameArrived(EventToken token) = 0;
    virtual HRESULT STDMETHODCALLTYPE CreateCaptureSession(ICaptureItem *item, ICaptureSession **result) = 0;
    virtual HRESULT STDMETHODCALLTYPE get_DispatcherQueue(IInspectable **value) = 0;
};
// Windows.Graphics.Capture.IDirect3D11CaptureFramePoolStatics2
struct ICapturePoolStatics2 : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE CreateFreeThreaded(IRtDevice *device, int pixelFormat, INT32 buffers, SizeInt32 size,
                                                         ICapturePool **result) = 0;
};
// Windows.Foundation.IClosable
struct IRtClosable : IInspectable {
    virtual HRESULT STDMETHODCALLTYPE Close() = 0;
};

// EN: WinRT, D3D11 interop and DWM functions, loaded at run time from the system folder.
// IT: funzioni WinRT, interop D3D11 e DWM, caricate a run time dalla cartella di sistema.
struct Api {
    using RoInitializeFn = HRESULT(WINAPI *)(int);
    using RoUninitializeFn = void(WINAPI *)();
    using RoGetActivationFactoryFn = HRESULT(WINAPI *)(HSTRING, REFIID, void **);
    using CreateStringFn = HRESULT(WINAPI *)(PCWSTR, UINT32, HSTRING *);
    using DeleteStringFn = HRESULT(WINAPI *)(HSTRING);
    using CreateDeviceFn = HRESULT(WINAPI *)(IDXGIDevice *, IInspectable **);
    using WindowAttributeFn = HRESULT(WINAPI *)(HWND, DWORD, PVOID, DWORD);

    RoInitializeFn roInitialize = nullptr;
    RoUninitializeFn roUninitialize = nullptr;
    RoGetActivationFactoryFn roGetActivationFactory = nullptr;
    CreateStringFn createString = nullptr;
    DeleteStringFn deleteString = nullptr;
    CreateDeviceFn createDevice = nullptr;
    WindowAttributeFn windowAttribute = nullptr;   // EN: optional / IT: facoltativa

    bool ok() const
    {
        return roInitialize && roUninitialize && roGetActivationFactory && createString && deleteString && createDevice;
    }
};

template <class F>
F proc(HMODULE module, const char *name)
{
    // EN: through void(*)(): no warning for the cast of the function type. / IT: passando da void(*)(): nessun avviso per il cast del tipo di funzione.
    return module ? reinterpret_cast<F>(reinterpret_cast<void (*)()>(GetProcAddress(module, name))) : nullptr;
}

const Api &api()
{
    static const Api loaded = []() {
        Api a;
        const HMODULE combase = LoadLibraryExW(L"combase.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        a.roInitialize = proc<Api::RoInitializeFn>(combase, "RoInitialize");
        a.roUninitialize = proc<Api::RoUninitializeFn>(combase, "RoUninitialize");
        a.roGetActivationFactory = proc<Api::RoGetActivationFactoryFn>(combase, "RoGetActivationFactory");
        a.createString = proc<Api::CreateStringFn>(combase, "WindowsCreateString");
        a.deleteString = proc<Api::DeleteStringFn>(combase, "WindowsDeleteString");
        const HMODULE d3d11 = LoadLibraryExW(L"d3d11.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        a.createDevice = proc<Api::CreateDeviceFn>(d3d11, "CreateDirect3D11DeviceFromDXGIDevice");
        const HMODULE dwm = LoadLibraryExW(L"dwmapi.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        a.windowAttribute = proc<Api::WindowAttributeFn>(dwm, "DwmGetWindowAttribute");
        return a;
    }();
    return loaded;
}

HRESULT activationFactory(const wchar_t *className, const GUID &iid, void **out)
{
    const Api &a = api();
    HSTRING name = nullptr;
    HRESULT hr = a.createString(className, UINT32(std::wcslen(className)), &name);
    if (FAILED(hr)) return hr;
    hr = a.roGetActivationFactory(name, iid, out);
    a.deleteString(name);
    return hr;
}
} // namespace

struct WindowGrabber::Impl {
    bool roInit = false;
    HWND hwnd = nullptr;
    QString title;
    Com<ID3D11Device> device;
    Com<ID3D11DeviceContext> context;
    Com<IRtDevice> rtDevice;
    Com<ICaptureItem> item;
    Com<ICapturePool> pool;
    Com<ICaptureSession> session;
    SizeInt32 poolSize = { 0, 0 };
    Com<ID3D11Texture2D> staging;
    int stagingSide = 0;
    std::vector<uint8_t> square;     // EN: centre square RGB888, only up to 240 / IT: quadrato centrale RGB888, solo fino a 240

    void closeAll()
    {
        Com<IRtClosable> closable;
        if (session && SUCCEEDED(session->QueryInterface(IID_Closable, closable.putVoid()))) closable->Close();
        session.reset();
        if (pool && SUCCEEDED(pool->QueryInterface(IID_Closable, closable.putVoid()))) closable->Close();
        pool.reset();
        item.reset();
        staging.reset();
        stagingSide = 0;
        rtDevice.reset();
        context.reset();
        device.reset();
        hwnd = nullptr;
        poolSize = { 0, 0 };
    }

    // EN: square BGRA side x side (rows of pitch bytes) -> RGB888 240x240. Up to 240: the bilinear enlargement of the
    //     screen capture; larger: mean of the source pixels of each output pixel, so nothing flickers when reduced,
    //     in one pass over the rows, read in order (about 0.5 ms for a 500 px window).
    // IT: quadrato BGRA lato x lato (righe da pitch byte) -> RGB888 240x240. Fino a 240: l'ingrandimento bilineare
    //     della cattura dello schermo; piu' grande: media dei pixel della sorgente di ogni pixel di uscita, cosi'
    //     ridotto non sfarfalla, in una sola passata sulle righe, lette in ordine (circa 0,5 ms per una finestra da 500 px).
    void toRgb240(const uint8_t *bgra, size_t pitch, int side, uint8_t *dst)
    {
        if (side <= Side) {
            square.resize(size_t(side) * side * 3);
            for (int y = 0; y < side; ++y) {
                const uint8_t *in = bgra + size_t(y) * pitch;
                uint8_t *out = square.data() + size_t(y) * side * 3;
                for (int x = 0; x < side; ++x, in += 4, out += 3) {
                    out[0] = in[2];
                    out[1] = in[1];
                    out[2] = in[0];
                }
            }
            CaptureGeometry::scaleTo240(square.data(), side, dst);
            return;
        }
        int edge[Side + 1];
        for (int u = 0; u <= Side; ++u) edge[u] = int(qint64(u) * side / Side);
        uint32_t acc[Side * 3];
        for (int v = 0; v < Side; ++v) {
            std::memset(acc, 0, sizeof(acc));
            const int y0 = edge[v], y1 = edge[v + 1];
            for (int y = y0; y < y1; ++y) {
                const uint8_t *in = bgra + size_t(y) * pitch;
                uint32_t *sum = acc;
                for (int u = 0; u < Side; ++u, sum += 3) {
                    const int x1 = edge[u + 1];
                    uint32_t r = 0, g = 0, b = 0;
                    for (int x = edge[u]; x < x1; ++x) {
                        const uint8_t *px = in + x * 4;
                        b += px[0];
                        g += px[1];
                        r += px[2];
                    }
                    sum[0] += r;
                    sum[1] += g;
                    sum[2] += b;
                }
            }
            uint8_t *out = dst + size_t(v) * Side * 3;
            const uint32_t rows = uint32_t(y1 - y0);
            for (int u = 0; u < Side; ++u) {
                const uint32_t n = rows * uint32_t(edge[u + 1] - edge[u]);
                for (int c = 0; c < 3; ++c) out[u * 3 + c] = uint8_t((acc[u * 3 + c] + n / 2) / n);
            }
        }
    }
};

WindowGrabber::WindowGrabber()
    : d(new Impl)
{
}

WindowGrabber::~WindowGrabber()
{
    d->closeAll();
    if (d->roInit) api().roUninitialize();   // EN: same thread as RoInitialize / IT: stesso thread di RoInitialize
}

bool WindowGrabber::isOpen() const
{
    return bool(d->session);
}

void WindowGrabber::close()
{
    d->closeAll();
}

// EN: hidden (e.g. the S key of the game) or minimized: Windows Graphics Capture sends no new images and the
//     scope would stay still on the last one. Only covered by other windows is fine: it is still captured.
// IT: nascosta (es. il tasto S del gioco) o ridotta a icona: Windows Graphics Capture non manda immagini nuove e
//     il mirino resterebbe fermo sull'ultima. Solo coperta da altre finestre va bene: si cattura lo stesso.
static bool windowShown(HWND hwnd)
{
    return IsWindowVisible(hwnd) && !IsIconic(hwnd);
}

static QString hiddenError(const QString &title)
{
    return QCoreApplication::translate("ScreenCapture", "window \"%1\" hidden or minimized: show it again").arg(title);
}

bool WindowGrabber::open(const QString &title, QString *error)
{
    d->closeAll();
    const Api &a = api();
    if (!a.ok()) {
        *error = QCoreApplication::translate("ScreenCapture", "Windows Graphics Capture not available (Windows 10 1903 or later is needed)");
        return false;
    }
    if (!d->roInit) {
        // EN: S_OK or S_FALSE: ours, undone at the end; RPC_E_CHANGED_MODE: the thread already has COM, it works the same.
        // IT: S_OK o S_FALSE: nostro, si annulla alla fine; RPC_E_CHANGED_MODE: il thread ha gia' COM, funziona lo stesso.
        d->roInit = SUCCEEDED(a.roInitialize(1 /* RO_INIT_MULTITHREADED */));
    }

    const std::wstring wtitle = title.toStdWString();
    const HWND hwnd = wtitle.empty() ? nullptr : FindWindowW(nullptr, wtitle.c_str());
    if (!hwnd) {
        *error = QCoreApplication::translate("ScreenCapture", "window \"%1\" not found: start the game and keep its scope window open").arg(title);
        return false;
    }
    if (!windowShown(hwnd)) {
        *error = hiddenError(title);
        return false;
    }

    auto fail = [&](HRESULT hr) {
        *error = QCoreApplication::translate("ScreenCapture", "capture of the window not started (%1)").arg(hex(hr));
        d->closeAll();
        return false;
    };

    // EN: first the parts of Windows Graphics Capture: if they fail (e.g. Windows older than 1903) no Direct3D device
    //     is created at every retry.
    // IT: prima le parti di Windows Graphics Capture: se falliscono (es. Windows precedente al 1903) nessun dispositivo
    //     Direct3D si crea a ogni nuovo tentativo.
    Com<ICapturePoolStatics2> statics;
    HRESULT hr = activationFactory(L"Windows.Graphics.Capture.Direct3D11CaptureFramePool", IID_PoolStatics2, statics.putVoid());
    if (FAILED(hr)) {
        *error = QCoreApplication::translate("ScreenCapture", "Windows Graphics Capture not available (Windows 10 1903 or later is needed)");
        d->closeAll();
        return false;
    }
    Com<ICaptureItemInterop> interop;
    hr = activationFactory(L"Windows.Graphics.Capture.GraphicsCaptureItem", IID_ItemInterop, interop.putVoid());
    if (FAILED(hr)) return fail(hr);
    hr = interop->CreateForWindow(hwnd, IID_Item, d->item.putVoid());
    if (FAILED(hr)) return fail(hr);

    // EN: own device on the default graphics card: Windows Graphics Capture also works across cards.
    // IT: dispositivo proprio sulla scheda video predefinita: Windows Graphics Capture funziona anche tra schede diverse.
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels,
                           UINT(std::size(levels)), D3D11_SDK_VERSION, d->device.put(), nullptr, d->context.put());
    if (FAILED(hr)) {
        *error = QCoreApplication::translate("ScreenCapture", "Direct3D 11 device not created (%1)").arg(hex(hr));
        d->closeAll();
        return false;
    }
    Com<IDXGIDevice> dxgi;
    hr = d->device->QueryInterface(__uuidof(IDXGIDevice), dxgi.putVoid());
    if (FAILED(hr)) return fail(hr);
    Com<IInspectable> inspectable;
    hr = a.createDevice(dxgi.get(), inspectable.put());
    if (FAILED(hr)) return fail(hr);
    hr = inspectable->QueryInterface(IID_RtDevice, d->rtDevice.putVoid());
    if (FAILED(hr)) return fail(hr);
    SizeInt32 size = { 0, 0 };
    d->item->get_Size(&size);
    size.Width = std::max(size.Width, 1);
    size.Height = std::max(size.Height, 1);

    // EN: free threaded: the frames are taken from this thread with TryGetNextFrame, no event and no message loop.
    // IT: free threaded: i frame si prendono da questo thread con TryGetNextFrame, niente eventi ne' ciclo dei messaggi.
    hr = statics->CreateFreeThreaded(d->rtDevice.get(), PixelFormatBgra8, PoolBuffers, size, d->pool.put());
    if (FAILED(hr)) return fail(hr);
    d->poolSize = size;
    hr = d->pool->CreateCaptureSession(d->item.get(), d->session.put());
    if (FAILED(hr)) return fail(hr);
    // EN: optional: no mouse pointer and, where Windows allows it, no yellow border.
    // IT: facoltativi: niente puntatore del mouse e, dove Windows lo permette, niente bordo giallo.
    Com<ICaptureSession2> session2;
    if (SUCCEEDED(d->session->QueryInterface(IID_Session2, session2.putVoid()))) session2->put_IsCursorCaptureEnabled(0);
    Com<ICaptureSession3> session3;
    if (SUCCEEDED(d->session->QueryInterface(IID_Session3, session3.putVoid()))) session3->put_IsBorderRequired(0);
    hr = d->session->StartCapture();
    if (FAILED(hr)) return fail(hr);
    d->hwnd = hwnd;
    d->title = title;
    return true;
}

WindowGrabber::Result WindowGrabber::grab(uint8_t *dst, QString *error)
{
    if (!d->session) {
        *error = QStringLiteral("-");
        return Result::Lost;
    }
    if (!IsWindow(d->hwnd)) {
        *error = QCoreApplication::translate("ScreenCapture", "window closed");
        return Result::Lost;
    }
    if (!windowShown(d->hwnd)) {
        *error = hiddenError(d->title);
        return Result::Lost;
    }
    // EN: only the newest image counts: the older ones go back to the pool at once.
    // IT: conta solo l'immagine piu' recente: le piu' vecchie tornano subito al pool.
    Com<ICaptureFrame> frame;
    for (;;) {
        Com<ICaptureFrame> next;
        const HRESULT hr = d->pool->TryGetNextFrame(next.put());
        if (FAILED(hr)) {
            *error = QCoreApplication::translate("ScreenCapture", "capture error (%1)").arg(hex(hr));
            return Result::Lost;
        }
        if (!next) break;
        frame.attach(next.detach());
    }
    if (!frame) return Result::None;

    SizeInt32 content = { 0, 0 };
    frame->get_ContentSize(&content);
    Result result = Result::None;
    {
        Com<IInspectable> surface;
        Com<IDxgiAccess> access;
        Com<ID3D11Texture2D> texture;
        HRESULT hr = frame->get_Surface(surface.put());
        if (SUCCEEDED(hr)) hr = surface->QueryInterface(IID_DxgiAccess, access.putVoid());
        if (SUCCEEDED(hr)) hr = access->GetInterface(__uuidof(ID3D11Texture2D), texture.putVoid());
        if (FAILED(hr)) {
            *error = QCoreApplication::translate("ScreenCapture", "capture error (%1)").arg(hex(hr));
            return Result::Lost;
        }
        D3D11_TEXTURE2D_DESC td;
        texture->GetDesc(&td);
        if (td.Format != DXGI_FORMAT_B8G8R8A8_UNORM && td.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) {
            *error = QCoreApplication::translate("ScreenCapture", "window format %1 not supported").arg(int(td.Format));
            return Result::Lost;
        }
        const int fw = std::min(int(content.Width), int(td.Width));
        const int fh = std::min(int(content.Height), int(td.Height));

        // EN: the image covers the visible frame of the window (title bar included); the client area is found
        //     in proportion, so it is right also when Windows scales a game that is not DPI aware.
        // IT: l'immagine copre la cornice visibile della finestra (barra del titolo compresa); l'area client si
        //     trova in proporzione, cosi' e' giusta anche quando Windows scala un gioco che non gestisce i DPI.
        RECT bounds = {};
        const Api &a = api();
        if (!(a.windowAttribute && SUCCEEDED(a.windowAttribute(d->hwnd, ExtendedFrameBounds, &bounds, sizeof(bounds))))
            && !GetWindowRect(d->hwnd, &bounds))
            return Result::None;
        RECT client = {};
        POINT origin = { 0, 0 };
        if (!GetClientRect(d->hwnd, &client) || !ClientToScreen(d->hwnd, &origin)) return Result::None;
        const int bw = bounds.right - bounds.left, bh = bounds.bottom - bounds.top;
        if (bw <= 0 || bh <= 0 || fw <= 0 || fh <= 0) return Result::None;
        const double sx = double(fw) / bw, sy = double(fh) / bh;
        const int cx = std::clamp(int(std::lround((origin.x - bounds.left) * sx)), 0, fw);
        const int cy = std::clamp(int(std::lround((origin.y - bounds.top) * sy)), 0, fh);
        const int cw = std::min(int(std::lround(client.right * sx)), fw - cx);
        const int ch = std::min(int(std::lround(client.bottom * sy)), fh - cy);
        const int side = std::min(cw, ch);   // EN: centre square of the client area / IT: quadrato centrale dell'area client
        if (side >= 16) {
            const int x0 = cx + (cw - side) / 2, y0 = cy + (ch - side) / 2;
            D3D11_TEXTURE2D_DESC sdesc = {};
            if (d->staging) d->staging->GetDesc(&sdesc);
            if (!d->staging || d->stagingSide != side || sdesc.Format != td.Format) {
                D3D11_TEXTURE2D_DESC sd = {};
                sd.Width = sd.Height = UINT(side);
                sd.MipLevels = 1;
                sd.ArraySize = 1;
                sd.Format = td.Format;
                sd.SampleDesc.Count = 1;
                sd.Usage = D3D11_USAGE_STAGING;
                sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                d->stagingSide = 0;
                hr = d->device->CreateTexture2D(&sd, nullptr, d->staging.put());
                if (FAILED(hr)) {
                    *error = QCoreApplication::translate("ScreenCapture", "capture error (%1)").arg(hex(hr));
                    return Result::Lost;
                }
                d->stagingSide = side;
            }
            const D3D11_BOX box = { UINT(x0), UINT(y0), 0, UINT(x0 + side), UINT(y0 + side), 1 };
            d->context->CopySubresourceRegion(d->staging.get(), 0, 0, 0, 0, texture.get(), 0, &box);
            // EN: Map waits for the copy, so the frame goes back to the pool only after it. / IT: Map aspetta la copia, cosi' il frame torna al pool solo dopo.
            D3D11_MAPPED_SUBRESOURCE mapped;
            hr = d->context->Map(d->staging.get(), 0, D3D11_MAP_READ, 0, &mapped);
            if (FAILED(hr)) {
                *error = QCoreApplication::translate("ScreenCapture", "capture error (%1)").arg(hex(hr));
                return Result::Lost;
            }
            d->toRgb240(static_cast<const uint8_t *>(mapped.pData), size_t(mapped.RowPitch), side, dst);
            d->context->Unmap(d->staging.get(), 0);
            result = Result::Frame;
        }
    }
    frame.reset();

    // EN: the window changed size: the pool follows it from the next image. / IT: la finestra ha cambiato dimensione: il pool la segue dalla prossima immagine.
    if (content.Width > 0 && content.Height > 0
        && (content.Width != d->poolSize.Width || content.Height != d->poolSize.Height)) {
        const HRESULT hr = d->pool->Recreate(d->rtDevice.get(), PixelFormatBgra8, PoolBuffers, content);
        if (FAILED(hr)) {
            *error = QCoreApplication::translate("ScreenCapture", "capture error (%1)").arg(hex(hr));
            return Result::Lost;
        }
        d->poolSize = content;
    }
    return result;
}
