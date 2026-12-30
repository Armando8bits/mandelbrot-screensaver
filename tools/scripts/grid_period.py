# Busca patrones periódicos: los 4 picos más altos del espectro (x e y)
# tras quitar la forma grande con un desenfoque 9x9.
#   python grid_period.py <imagen> [imagen ...]
import sys, numpy as np
from PIL import Image
for path in sys.argv[1:]:
    a = np.asarray(Image.open(path).convert('L'), dtype=np.float64)
    a = a[100:-100, 200:-200]
    # quitar la forma grande: restar un desenfoque 9x9
    from numpy.lib.stride_tricks import sliding_window_view
    k = 9
    pad = np.pad(a, k//2, mode='edge')
    blur = sliding_window_view(pad, (k, k)).mean(axis=(2, 3))
    hp = a - blur
    fx = np.abs(np.fft.rfft(hp, axis=1)).mean(axis=0)
    fy = np.abs(np.fft.rfft(hp, axis=0)).mean(axis=1)
    def peaks(f, n):
        f = f.copy(); f[:3] = 0
        idx = np.argsort(f)[-4:][::-1]
        return ', '.join(f'periodo {n/i:.2f}px ({f[i]/np.median(f):.1f}x)' for i in idx)
    print(path.split('\\')[-1].split('/')[-1], '| x:', peaks(fx, hp.shape[1]), '| y:', peaks(fy, hp.shape[0]))
