#!/usr/bin/env bash
# UHD Player - authors a small NTSC DVD (two titles, a two-button menu) for tests.
# Needs ffmpeg, dvdauthor (spumux) and genisoimage; Pillow for the button images.
set -euo pipefail
out=${1:-build/test-media}
mkdir -p "$out" && cd "$out"
ffmpeg -loglevel error -y -f lavfi -i "testsrc2=size=720x480:rate=30000/1001:duration=20" \
    -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=20" -target ntsc-dvd -aspect 16:9 title.mpg
ffmpeg -loglevel error -y -f lavfi -i "smptebars=size=720x480:rate=30000/1001:duration=8" \
    -f lavfi -i "sine=frequency=660:sample_rate=48000:duration=8" -target ntsc-dvd -aspect 16:9 title2.mpg
ffmpeg -loglevel error -y -f lavfi -i "color=c=navy:size=720x480:rate=30000/1001:duration=4" \
    -f lavfi -i "anullsrc=r=48000:cl=stereo" -t 4 -target ntsc-dvd -aspect 16:9 menu_bg.mpg
python3 - <<'PY'
from PIL import Image, ImageDraw
def img(color):
    im = Image.new('RGB', (720, 480), (0, 0, 0))
    d = ImageDraw.Draw(im)
    for x, y in [(240, 180), (240, 280)]:
        d.rectangle([x, y, x + 240, y + 60], outline=color, width=6)
    return im.convert('P', palette=Image.ADAPTIVE, colors=4)
img((255, 255, 255)).save('normal.png'); img((255, 255, 0)).save('highlight.png'); img((255, 0, 0)).save('select.png')
PY
cat > menu.xml <<'XML'
<subpictures format="NTSC"><stream><spu force="yes" start="00:00:00.00" image="normal.png" highlight="highlight.png" select="select.png" transparent="000000" autooutline="infer" outlinewidth="6" autoorder="rows"/></stream></subpictures>
XML
spumux menu.xml < menu_bg.mpg > menu.mpg 2>/dev/null
cat > dvd.xml <<'XML'
<dvdauthor dest="DVD">
 <vmgm><menus><pgc entry="title"><vob file="menu.mpg" pause="inf"/>
   <button>jump title 1;</button><button>jump title 2;</button></pgc></menus></vmgm>
 <titleset><titles><video aspect="16:9" widescreen="nopanscan"/><audio lang="en"/>
   <pgc><vob file="title.mpg" chapters="0,0:05,0:10,0:15"/><post>call vmgm menu 1;</post></pgc>
   <pgc><vob file="title2.mpg"/><post>call vmgm menu 1;</post></pgc>
 </titles></titleset>
</dvdauthor>
XML
rm -rf DVD && VIDEO_FORMAT=NTSC dvdauthor -x dvd.xml >/dev/null 2>&1
genisoimage -quiet -dvd-video -V TEST_MOVIE_DISC1 -o test-dvd.iso DVD
echo "$out/test-dvd.iso"
