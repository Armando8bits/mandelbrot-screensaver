# Trama de la acumulación: altura del pico del espectro horizontal en el
# período esperado (1/rs píxeles), relativa a la mediana del espectro.
#   python grid_peak.py <periodo_px> <imagen> [imagen ...]
# Una imagen sin trama da ~1.5-2.5 (la del propio fractal); más es trama.
import numpy as np, sys
from PIL import Image
def peak(path, period):
    a=np.asarray(Image.open(path).convert('RGB')).astype(float).mean(2); h,w=a.shape
    L=a[h//2-200:h//2+200, w//2-400:w//2+400]
    F=np.abs(np.fft.rfft(L-L.mean(1,keepdims=True),axis=1)).mean(0); n=L.shape[1]
    k=n/period; ks=range(int(k)-3,int(k)+4)
    return max(F[i] for i in ks)/np.median(F[int(n/12):int(n/2.2)])
per=float(sys.argv[1])
for p in sys.argv[2:]: print(p, round(peak(p,per),2))
