// Captura lo que sale por el monitor principal (DXGI Desktop Duplication),
// que a diferencia de una captura GDI ve también el protector a pantalla
// completa:
//   screen_capture <carpeta> <cantidad> <intervalo_ms> [espera_inicial_ms]
// Guarda <carpeta>\c001.bmp, c002.bmp, ...
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <cstdio>
#include <string>
#include <vector>

static void saveBmp(const std::string& path, const unsigned char* src, int pitch, int w, int h) {
    int stride = w * 3 + (4 - (w * 3) % 4) % 4;
    std::vector<unsigned char> px(stride * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const unsigned char* s = src + (h - 1 - y) * pitch + x * 4;
            unsigned char* d = &px[y * stride + x * 3];
            d[0] = s[0]; d[1] = s[1]; d[2] = s[2];
        }
    BITMAPINFOHEADER bi{sizeof(bi), w, h, 1, 24, BI_RGB};
    BITMAPFILEHEADER bf{0x4D42, (DWORD)(sizeof(bf) + sizeof(bi) + px.size()), 0, 0, sizeof(bf) + sizeof(bi)};
    FILE* f = fopen(path.c_str(), "wb"); fwrite(&bf, sizeof bf, 1, f); fwrite(&bi, sizeof bi, 1, f); fwrite(px.data(), 1, px.size(), f); fclose(f);
}

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc < 4) { puts("uso: screen_capture <carpeta> <cantidad> <intervalo_ms> [espera_inicial_ms]"); return 1; }
    std::string dir = argv[1]; int count = atoi(argv[2]), interval = atoi(argv[3]);
    int initial = argc > 4 ? atoi(argv[4]) : 0;
    ID3D11Device* dev; ID3D11DeviceContext* ctx;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))) { puts("D3D11 falló"); return 1; }
    IDXGIDevice* dxdev; dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxdev);
    IDXGIAdapter* ad; dxdev->GetAdapter(&ad);
    IDXGIOutput* out; ad->EnumOutputs(0, &out);
    IDXGIOutput1* out1; out->QueryInterface(__uuidof(IDXGIOutput1), (void**)&out1);
    IDXGIOutputDuplication* dup = nullptr;
    auto open = [&]() { if (dup) { dup->Release(); dup = nullptr; } return SUCCEEDED(out1->DuplicateOutput(dev, &dup)); };
    if (!open()) { puts("DuplicateOutput falló"); return 1; }
    ID3D11Texture2D* staging = nullptr; int W = 0, H = 0;
    Sleep(initial);
    DWORD start = GetTickCount();
    for (int i = 1; i <= count; ++i) {
        DWORD target = start + (DWORD)(i - 1) * interval;
        while ((int)(target - GetTickCount()) > 0) Sleep(5);
        // Soltar cuadros acumulados y quedarse con uno nuevo.
        bool got = false;
        for (int tries = 0; tries < 40 && !got; ++tries) {
            DXGI_OUTDUPL_FRAME_INFO fi; IDXGIResource* res = nullptr;
            HRESULT hr = dup->AcquireNextFrame(100, &fi, &res);
            if (hr == DXGI_ERROR_WAIT_TIMEOUT) continue;
            if (hr == DXGI_ERROR_ACCESS_LOST) { open(); continue; }
            if (FAILED(hr)) { printf("AcquireNextFrame 0x%08lx\n", hr); open(); continue; }
            if (fi.LastPresentTime.QuadPart == 0) { res->Release(); dup->ReleaseFrame(); continue; }
            ID3D11Texture2D* tex; res->QueryInterface(__uuidof(ID3D11Texture2D), (void**)&tex);
            D3D11_TEXTURE2D_DESC d; tex->GetDesc(&d);
            if (!staging) {
                W = d.Width; H = d.Height;
                d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
                dev->CreateTexture2D(&d, nullptr, &staging);
            }
            ctx->CopyResource(staging, tex);
            tex->Release(); res->Release(); dup->ReleaseFrame();
            got = true;
        }
        if (!got) { printf("captura %d: sin cuadro nuevo\n", i); continue; }
        D3D11_MAPPED_SUBRESOURCE m; ctx->Map(staging, 0, D3D11_MAP_READ, 0, &m);
        char name[64]; snprintf(name, sizeof name, "\\c%03d.bmp", i);
        saveBmp(dir + name, (unsigned char*)m.pData, m.RowPitch, W, H);
        ctx->Unmap(staging, 0);
        printf("captura %d a %.1fs\n", i, (GetTickCount() - start) / 1000.0 + initial / 1000.0);
        fflush(stdout);
    }
    return 0;
}
