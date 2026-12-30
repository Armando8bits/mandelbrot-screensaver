# Simulador de la acumulación temporal (mismo algoritmo que el shader de
# src/renderer/renderer.cpp), sobre una imagen de referencia fija.
#
#   python accum_sim.py <referencia.ppm> '<lista JSON de configuraciones>'
#
# La referencia sale de reference_image (escala 6e-16, p. ej. 2732x1536).
# Cada configuración: {"rs":0.17,"zpf":1.045,"frames":40,"sigma":1.0,
# "fill":0.02,"cap":8,"decay":"none","save":"salida.png"(opcional)}.
# Mide error contra la referencia, trama (autocorrelación al período 1/rs)
# y detalle (energía de alta frecuencia).
import sys, json, numpy as np
from PIL import Image

G = np.asarray(Image.open(sys.argv[1]), dtype=np.float32)[::-1] / 255.0   # fila 0 = abajo
H2, W2 = G.shape[:2]
SW, SH = 1366, 768
A = SW / SH
A2 = W2 / H2

def bilinear(img, fx, fy):
    h, w = img.shape[:2]
    fx = np.clip(fx, 0, w - 1); fy = np.clip(fy, 0, h - 1)
    x0 = np.floor(fx).astype(int); y0 = np.floor(fy).astype(int)
    x1 = np.minimum(x0 + 1, w - 1); y1 = np.minimum(y0 + 1, h - 1)
    ax = (fx - x0)[..., None]; ay = (fy - y0)[..., None]
    return (img[y0, x0] * (1 - ax) * (1 - ay) + img[y0, x1] * ax * (1 - ay)
            + img[y1, x0] * (1 - ax) * ay + img[y1, x1] * ax * ay)

def catmull_rom(img, fx, fy):
    h, w = img.shape[:2]
    x1 = np.floor(fx).astype(int); y1 = np.floor(fy).astype(int)
    tx = fx - x1; ty = fy - y1
    def wts(t):
        return [-0.5 * t + t * t - 0.5 * t ** 3,
                1 - 2.5 * t * t + 1.5 * t ** 3,
                0.5 * t + 2 * t * t - 1.5 * t ** 3,
                -0.5 * t * t + 0.5 * t ** 3]
    wx = wts(tx); wy = wts(ty)
    out = np.zeros(fx.shape + (img.shape[2],), np.float32)
    for j in range(4):
        yy = np.clip(y1 - 1 + j, 0, h - 1)
        for i in range(4):
            xx = np.clip(x1 - 1 + i, 0, w - 1)
            out += img[yy, xx] * (wx[i] * wy[j])[..., None]
    return out

def truth(wx, wy):      # coordenadas del plano (unidades: medio alto de la referencia = 1)
    return bilinear(G, (wx + A2) / (2.0 / H2) - 0.5, (wy + 1.0) / (2.0 / H2) - 0.5)

def halton(i, b):
    r, f = 0.0, 1.0 / b
    while i > 0:
        r += f * (i % b); i //= b; f /= b
    return r - 0.5

u = (np.arange(SW) + 0.5) / SW
v = (np.arange(SH) + 0.5) / SH
U, V = np.meshgrid(u, v)

def frame(s, rs, jx, jy):
    hf = int(SH * rs); wf = int(SW * rs); af = wf / hf
    i = np.arange(wf); k = np.arange(hf)
    I, K = np.meshgrid(i, k)
    return truth(-s * af + (I + jx) * (2 * s / hf), -s + (K + jy) * (2 * s / hf)), wf, hf

def run(p):
    rs, zpf, n = p['rs'], p['zpf'], p['frames']
    sigma, fill, cap, decay = p['sigma'], p['fill'], p['cap'], p['decay']
    s0 = 0.95
    hist = None
    idx = 1
    rng = np.random.default_rng(1)
    for f in range(n):
        s = s0 / zpf ** f
        jx, jy = halton(idx, 2), halton(idx, 3)
        idx += int(rng.integers(3, 7))        # el hilo toma uno de cada ~5 pedidos
        F, wf, hf = frame(s, rs, jx, jy)
        tx = (U - 0.5) * A * hf + 0.5 * wf - jx
        ty = V * hf - jy
        dx = tx - np.floor(tx + 0.5); dy = ty - np.floor(ty + 0.5)
        w = np.exp(-(dx * dx + dy * dy) / (2 * sigma * sigma)) + fill
        color = bilinear(F, tx, ty)
        if hist is None:
            hist = np.zeros((SH, SW, 4), np.float32)
        else:
            ratio = 1.0 / zpf
            ou = 0.5 + (U - 0.5) * ratio; ov = 0.5 + (V - 0.5) * ratio
            hist = np.maximum(catmull_rom(hist, ou * SW - 0.5, ov * SH - 0.5), 0)
            d = {'s2': ratio ** 2, 's': ratio, 'none': 1.0}[decay]
            hist *= d
        hist[..., :3] += color * w[..., None]
        hist[..., 3] += w
        over = hist[..., 3] > cap
        hist[over] *= (cap / hist[over, 3])[..., None]
    disp = hist[..., :3] / np.maximum(hist[..., 3:], 1e-4)
    # lo que hace la app hoy: el último cuadro (sin corrimiento) estirado, con el medio texel corrido
    Fb, wf, hf = frame(s, rs, 0.0, 0.0)
    base = bilinear(Fb, U * wf - 0.5, V * hf - 0.5)
    ideal = truth((U - 0.5) * 2 * s * A, (V - 0.5) * 2 * s)
    return disp, base, ideal, 1.0 / rs

def lum(x): return x @ np.array([0.299, 0.587, 0.114], np.float32)

def hp(x):
    from scipy.ndimage import uniform_filter
    return x - uniform_filter(x, 7)

def grid_score(x, lag):
    h = hp(lum(x)); h -= h.mean(); var = (h * h).mean()
    L = int(round(lag))
    return np.mean([(h * np.roll(h, L, a)).mean() / var for a in (0, 1)])

def detail(x):          # energía de alta frecuencia (nitidez) relativa al ideal
    return float(np.sqrt((hp(lum(x)) ** 2).mean()))

if __name__ == '__main__':
    configs = json.loads(sys.argv[2])
    for p in configs:
        disp, base, ideal, lag = run(p)
        e = lambda x: float(np.abs(lum(x) - lum(ideal)).mean() * 255)
        print(json.dumps(p), f"| error base {e(base):.2f} acum {e(disp):.2f} | trama(lag {lag:.1f}) ideal {grid_score(ideal, lag):+.3f} base {grid_score(base, lag):+.3f} acum {grid_score(disp, lag):+.3f} | detalle ideal {detail(ideal):.4f} base {detail(base):.4f} acum {detail(disp):.4f}", flush=True)
        if p.get('save'):
            Image.fromarray((np.clip(np.concatenate([base, disp, ideal], 1)[::-1], 0, 1) * 255).astype(np.uint8)).save(p['save'])
