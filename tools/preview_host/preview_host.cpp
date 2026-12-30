// Imita el selector de protectores: una ventana con un recuadro hijo,
// lanza "<exe> /p <hwnd del recuadro>", captura, mide CPU y cierra.
//   preview_host <ruta del protector> [ancho=152] [alto=112] [segundos=10]
// Deja shot_3s.bmp y shot_end.bmp en la carpeta actual.
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>

static void pump(DWORD ms) {
    DWORD end = GetTickCount() + ms;
    while ((int)(end - GetTickCount()) > 0) {
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
        Sleep(10);
    }
}

static void shot(HWND child, const char* path) {
    RECT r; GetClientRect(child, &r);
    POINT p{0, 0}; ClientToScreen(child, &p);
    int w = r.right, h = r.bottom;
    HDC screen = GetDC(nullptr), mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, screen, p.x, p.y, SRCCOPY);
    BITMAPINFOHEADER bi{sizeof(bi), w, h, 1, 24, BI_RGB};
    int stride = ((w * 3 + 3) / 4) * 4;
    std::vector<unsigned char> px(stride * h);
    GetDIBits(mem, bmp, 0, h, px.data(), (BITMAPINFO*)&bi, DIB_RGB_COLORS);
    BITMAPFILEHEADER bf{0x4D42, (DWORD)(sizeof(bf) + sizeof(bi) + px.size()), 0, 0, sizeof(bf) + sizeof(bi)};
    FILE* f = fopen(path, "wb"); fwrite(&bf, sizeof bf, 1, f); fwrite(&bi, sizeof bi, 1, f); fwrite(px.data(), 1, px.size(), f); fclose(f);
    // cuántos colores distintos hay (negro uniforme = no dibujó nada)
    long dark = 0; for (size_t i = 0; i < px.size(); i += 3) if (px[i] + px[i+1] + px[i+2] < 15) ++dark;
    printf("captura %s %dx%d, pixeles casi negros %.0f%%\n", path, w, h, 100.0 * dark / (w * h));
    DeleteObject(bmp); DeleteDC(mem); ReleaseDC(nullptr, screen);
}

static double cpuSeconds(HANDLE p) {
    FILETIME c, e, k, u; GetProcessTimes(p, &c, &e, &k, &u);
    auto t = [](FILETIME f) { return ((ULONGLONG)f.dwHighDateTime << 32 | f.dwLowDateTime) / 1e7; };
    return t(k) + t(u);
}

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    if (argc < 2) { puts("uso: preview_host <ruta del protector> [ancho] [alto] [segundos]"); return 1; }
    const char* exe = argv[1];
    int w = argc > 2 ? atoi(argv[2]) : 152, h = argc > 3 ? atoi(argv[3]) : 112;
    int seconds = argc > 4 ? atoi(argv[4]) : 10;
    HWND top = CreateWindowExW(WS_EX_TOPMOST, L"STATIC", L"host", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                               100, 100, w + 80, h + 100, nullptr, nullptr, nullptr, nullptr);
    HWND box = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_BLACKRECT,
                               20, 20, w, h, top, nullptr, nullptr, nullptr);
    pump(300);
    std::string cmd = std::string("\"") + exe + "\" /p " + std::to_string((unsigned long long)(uintptr_t)box);
    STARTUPINFOA si{sizeof(si)}; PROCESS_INFORMATION pi{};
    if (!CreateProcessA(nullptr, &cmd[0], nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) { printf("CreateProcess falló\n"); return 1; }
    printf("lanzado: %s\n", cmd.c_str());
    pump(3000);
    shot(box, "shot_3s.bmp");
    // el mouse pasa por encima: no debe cerrar
    RECT br; GetWindowRect(box, &br);
    SetCursorPos(br.left + 10, br.top + 10); pump(200); SetCursorPos(br.right - 10, br.bottom - 10); pump(800);
    printf("tras mover el mouse encima: %s\n", WaitForSingleObject(pi.hProcess, 0) == WAIT_TIMEOUT ? "sigue vivo" : "SE CERRO");
    double cpu0 = cpuSeconds(pi.hProcess); DWORD t0 = GetTickCount();
    pump(seconds * 1000);
    double cpu1 = cpuSeconds(pi.hProcess); double wall = (GetTickCount() - t0) / 1000.0;
    printf("CPU: %.2f nucleos en promedio durante %.1fs\n", (cpu1 - cpu0) / wall, wall);
    shot(box, "shot_end.bmp");
    DWORD tc = GetTickCount();
    DestroyWindow(top);
    DWORD r = WaitForSingleObject(pi.hProcess, 5000);
    // seguir bombeando no hace falta: la ventana ya no existe
    if (r == WAIT_OBJECT_0) { DWORD code; GetExitCodeProcess(pi.hProcess, &code); printf("salió %u ms después de cerrar el recuadro, código %lu\n", GetTickCount() - tc, code); }
    else { printf("NO salió en 5 s; lo termino\n"); TerminateProcess(pi.hProcess, 1); }
    return 0;
}
