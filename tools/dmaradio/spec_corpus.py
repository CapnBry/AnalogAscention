"""PC: averaged spectra of the dmacorpus DMA-W recordings (code 4, 16.15 MS/s reads): where the FM video sits."""
import sys
import numpy as np
sys.path.insert(0, '../dmastream/tools')
import dmsread
FS = 400e6 / 24.766
for f in sys.argv[1:]:
    r = dmsread.load(f, max_frames=4000)
    x = r.iq[:len(r.iq) // 4096 * 4096].reshape(-1, 4096)
    x = x - x.mean()
    P = np.mean(np.abs(np.fft.fftshift(np.fft.fft(x * np.hanning(4096), axis=1), axes=1)) ** 2, 0)
    fr = (np.arange(4096) - 2048) * FS / 4096 / 1e6
    Pd = 10 * np.log10(P / np.median(P))
    print(f.split('/')[-1], 'chain', set(r.frames['chain']), '9f8 %08x' % r.frames['r9f8'][0], 'frames', len(r.frames))
    for a in np.arange(-8, 8.01, 0.5):
        k = np.argmin(abs(fr - a)); print('  %+5.1f MHz %6.1f dB' % (a, Pd[max(0, k - 8):k + 8].mean()))
    # stamps: tpos (mcycle) against prod (items)
    t = r.frames['tpos'].astype(np.int64); p = r.frames['prod'].astype(np.int64)
    t = np.unwrap(t, period=2**32); p = np.unwrap(p, period=2**32)
    A = np.vstack([p, np.ones_like(p)]).T; c = np.linalg.lstsq(A, t, rcond=None)[0]; res = t - A @ c
    print('  stamps: %.4f cyc/item, residual sd %.0f cyc, p2p %.0f' % (c[0], res.std(), np.ptp(res)))
