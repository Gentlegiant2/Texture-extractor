# Makes a pretend finished scan (bricks), so the screens have something to show.
import json, random, struct, sys, os
from PIL import Image, ImageDraw, ImageFilter
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
W, H, w, h = 2048, 1536, 1024, 768
random.seed(1)
color = Image.new('RGB', (W, H), (150, 145, 138)); height = Image.new('L', (W, H), 40)
d, e = ImageDraw.Draw(color), ImageDraw.Draw(height)
for row in range(12):
    for col in range(-1, 9):
        x, y = col * 256 + (row % 2) * 128, row * 128
        tone = random.randint(-22, 22)
        d.rounded_rectangle((x + 8, y + 8, x + 248, y + 120), 12, fill=(168 + tone, 82 + tone // 2, 58 + tone // 3))
        e.rounded_rectangle((x + 8, y + 8, x + 248, y + 120), 12, fill=200 + tone)
grain = Image.effect_noise((W, H), 30)
color = Image.blend(color, Image.merge('RGB', (grain,) * 3), 0.12)
color.save(out + '/merged.jpg', quality=92); color.save(out + '/single.jpg', quality=92)
color.resize((480, 360)).save(out + '/thumb.jpg')
small = height.filter(ImageFilter.GaussianBlur(5)).resize((w, h))
px = small.load()
with open(out + '/height.r16', 'wb') as f:
    for y in range(h): f.write(struct.pack('<%dH' % w, *[px[x, y] * 257 for x in range(w)]))
normal = Image.new('RGB', (w, h)); n = normal.load()
for y in range(h):
    for x in range(w):
        dx = (px[min(x + 1, w - 1), y] - px[max(x - 1, 0), y]) / 40
        dy = (px[x, min(y + 1, h - 1)] - px[x, max(y - 1, 0)]) / 40
        l = (dx * dx + dy * dy + 1) ** 0.5
        n[x, y] = (int((-dx / l * .5 + .5) * 255), int((dy / l * .5 + .5) * 255), int((1 / l * .5 + .5) * 255))
normal.save(out + '/normal.png')
Image.new('L', (w, h), 170).convert('RGB').save(out + '/roughness.png')
json.dump(dict(width=W, height=H, map_width=w, map_height=h, height_range_mm=2.4, mm_per_map_pixel=0.1, maps_guessed=False,
    roughness=0.66, roughness_measured=0.8, normal_strength=1, sweep_used=0, white_from_flash=False, positions=6,
    positions_used=6, frames_used=18, seconds=30, crop=[64, 64, 1920, 1408], engine=6), open(out + '/merge.json', 'w'))
open(out + '/shots.jsonl', 'w').write('{}\n' * 6)
json.dump(dict(mode='NORMAL'), open(out + '/scan.json', 'w'))
