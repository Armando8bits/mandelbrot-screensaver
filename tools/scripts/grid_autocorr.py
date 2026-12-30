# Autocorrelación del detalle fino (imagen menos desenfoque 7x7) en
# desplazamientos de 1 a 15 píxeles; un máximo en 1/rs delata la trama.
#   python grid_autocorr.py <imagen>:<rs> [<imagen>:<rs> ...]
import sys, numpy as np
from PIL import Image
from numpy.lib.stride_tricks import sliding_window_view
for arg in sys.argv[1:]:
    path, rs = arg.split(':'); rs = float(rs)
    a = np.asarray(Image.open(path).convert('L'), dtype=np.float64)[60:-60, 100:-100]
    k = 7; pad = np.pad(a, k//2, mode='edge')
    hp = a - sliding_window_view(pad, (k, k)).mean(axis=(2, 3))
    hp -= hp.mean(); var = (hp*hp).mean()
    def ac(axis, lag):
        x = hp; y = np.roll(hp, lag, axis=axis)
        return (x*y).mean()/var
    lx = [ac(1, l) for l in range(1, 16)]; ly = [ac(0, l) for l in range(1, 16)]
    print(f"{path} esperado {1/rs:.1f}px")
    print('  x:', ' '.join(f'{l+1}:{v:+.2f}' for l, v in enumerate(lx)))
    print('  y:', ' '.join(f'{l+1}:{v:+.2f}' for l, v in enumerate(ly)))
