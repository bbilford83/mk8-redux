#!/usr/bin/env python3
# movie.py <in.mp4> <out.mp4.bc1>: a movie as pictures the game can show without a video decoder:
# 256x312, 15 a second, BC1 (40 KB each). Needs GStreamer with an H.264 decoder. See runtime/movie.c.
import subprocess, struct, sys
import numpy as np
W, H, FPS = 256, 312, 15

def bc1(p):                                    # p: H x W x 3 bytes
    b = p.reshape(H // 4, 4, W // 4, 4, 3).swapaxes(1, 2).reshape(-1, 16, 3).astype(np.int32)
    low, high = b.min(1), b.max(1)
    axis = (high - low).astype(np.float32)
    d = b - b.mean(1, keepdims=True)           # which way each color runs against the one that varies most
    main = np.argmax(axis, 1)
    axis *= np.where((d * np.take_along_axis(d, main[:, None, None], 2)).sum(1) < 0, -1, 1)
    t = (b * axis[:, None]).sum(2)
    rows = np.arange(len(b))
    ends = b[rows, t.argmax(1)], b[rows, t.argmin(1)]
    c = [(e[:, 0] * 31 + 127) // 255 << 11 | (e[:, 1] * 63 + 127) // 255 << 5 | (e[:, 2] * 31 + 127) // 255 for e in ends]
    c0, c1 = np.maximum(*c), np.minimum(*c)
    def back(v): return np.stack([(v >> 11) * 255 // 31, (v >> 5 & 63) * 255 // 63, (v & 31) * 255 // 31], 1)
    e0, e1 = back(c0), back(c1)
    colors = np.stack([e0, e1, (2 * e0 + e1) // 3, (e0 + 2 * e1) // 3], 1)
    pick = ((b[:, :, None] - colors[:, None]) ** 2).sum(3).argmin(2)
    pick[c0 == c1] = 0
    out = np.empty(len(b), dtype=[('a', '<u2'), ('b', '<u2'), ('i', '<u4')])
    out['a'], out['b'], out['i'] = c0, c1, (pick.astype(np.uint32) << np.arange(0, 32, 2, dtype=np.uint32)).sum(1)
    return out.tobytes()

g = subprocess.Popen(['gst-launch-1.0', '-q', 'filesrc', 'location=' + sys.argv[1], '!', 'qtdemux', '!', 'h264parse', '!', 'avdec_h264', '!',
                      'videorate', '!', f'video/x-raw,framerate={FPS}/1', '!', 'videoscale', '!', 'videoconvert', '!',
                      f'video/x-raw,format=RGB,width={W},height={H},pixel-aspect-ratio=1/1', '!', 'fdsink', 'fd=1'], stdout=subprocess.PIPE)
n = 0
with open(sys.argv[2], 'wb') as f:
    f.write(struct.pack('<4s3I', b'BC1M', W, H, FPS))
    while len(p := g.stdout.read(W * H * 3)) == W * H * 3: f.write(bc1(np.frombuffer(p, np.uint8).reshape(H, W, 3))); n += 1
if g.wait() or not n: sys.exit('movie.py: decoding failed')
print(n, 'pictures')
