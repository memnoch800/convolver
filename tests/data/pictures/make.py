"""Makes the pictures of test_pictures.cpp (needs Pillow): one 32 x 24 scene in
many formats, and its brightness as raw bytes (scene.raw)."""
import os
from PIL import Image, ImageDraw
os.chdir(os.path.dirname(os.path.abspath(__file__)))
g = Image.new('L', (32, 24), 30)
d = ImageDraw.Draw(g)
d.rectangle((3, 3, 12, 9), fill=230)
d.rectangle((19, 12, 29, 21), fill=140)
open('scene.raw', 'wb').write(g.tobytes())
rgb = g.convert('RGB')
rgb.save('rgb.png')
g.save('grey.png')
rgb.quantize(8).save('palette.png')
g16 = Image.new('I;16', g.size)
g16.putdata([v * 257 for v in g.getdata()])
g16.save('grey16.png')
faint = Image.new('I;16', g.size)
faint.putdata([v * 16 for v in g.getdata()])
faint.save('faint16.png')                       # a 12-bit scan in a 16-bit file
mask = Image.new('L', g.size, 0)
ImageDraw.Draw(mask).rectangle((3, 3, 12, 9), fill=255)
hidden = Image.new('RGBA', g.size, (255, 255, 255, 0))   # white hides in the clear part
hidden.paste(rgb, (0, 0), mask)
hidden.save('clear.png')
hidden.save('clear.webp', lossless=True, exact=True)
ink = Image.new('RGBA', g.size, (0, 0, 0, 0))
ImageDraw.Draw(ink).rectangle((3, 3, 12, 9), fill=(0, 0, 0, 255))
ink.save('ink.png')
rgb.save('progressive.jpg', quality=98, subsampling=0, progressive=True)
rgb.convert('CMYK').save('cmyk.jpg', quality=98, subsampling=0)
undo = {2: 0, 3: 3, 4: 1, 5: 5, 6: 2, 7: 6, 8: 4}
for o in range(1, 9):
    e = Image.Exif()
    e[0x112] = o
    (rgb.transpose(undo[o]) if o in undo else rgb).save(f'turned{o}.jpg', quality=98, subsampling=0, exif=e)
rgb.save('scene.bmp')
rgb.save('scene.tga')
rgb.save('scene.ppm')
rgb.save('moving.gif', save_all=True, append_images=[rgb.transpose(0)], duration=100)
rgb.save('moving.webp', save_all=True, append_images=[rgb.transpose(0)], duration=100, lossless=True)
rgb.save('scene.webp', lossless=True)
rgb.save('really_webp.jpg', format='WEBP', lossless=True)
rgb.save('scene.tiff', compression='tiff_lzw')
open('cut.png', 'wb').write(open('rgb.png', 'rb').read()[:60])
open('cut.webp', 'wb').write(open('scene.webp', 'rb').read()[:40])
open('empty.png', 'wb')
open('drawing.svg', 'w').write('<svg xmlns="http://www.w3.org/2000/svg"/>')
