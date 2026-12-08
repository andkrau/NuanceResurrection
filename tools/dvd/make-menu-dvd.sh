#!/bin/sh
# Authors an NTSC DVD-Video test disc (no CSS) with a menu: two buttons, "Title 1" (colour bars
# with a timecode) and "Title 2" (SMPTE bars with a timecode), each 20 s with a 1 kHz / 440 Hz
# AC-3 tone. The menu loops; selecting a button plays its title, which returns to the menu.
#   ./make-menu-dvd.sh OUT.iso
set -e
out=${1:-menu-dvd.iso}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

ff() { ffmpeg -loglevel error -y "$@"; }

ff -f lavfi -i "testsrc2=size=720x480:rate=30000/1001:duration=20" \
   -f lavfi -i "sine=frequency=1000:sample_rate=48000:duration=20" \
   -vf "drawtext=text='TITLE 1  %{pts\\:hms}':fontsize=40:fontcolor=white:box=1:boxcolor=black@0.6:x=40:y=40" \
   -target ntsc-dvd -aspect 4:3 -c:a ac3 -b:a 192k -ac 2 "$work/title1.mpg"
ff -f lavfi -i "smptebars=size=720x480:rate=30000/1001:duration=20" \
   -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=20" \
   -vf "drawtext=text='TITLE 2  %{pts\\:hms}':fontsize=40:fontcolor=white:box=1:boxcolor=black@0.6:x=40:y=40" \
   -target ntsc-dvd -aspect 4:3 -c:a ac3 -b:a 192k -ac 2 "$work/title2.mpg"

# menu background: dark blue with two labels
ff -f lavfi -i "color=c=0x102050:size=720x480:rate=30000/1001:duration=4" \
   -f lavfi -i "anullsrc=r=48000:cl=stereo" -t 4 \
   -vf "drawtext=text='NUANCE MENU TEST':fontsize=44:fontcolor=white:x=(w-tw)/2:y=80,drawtext=text='Title 1':fontsize=40:fontcolor=white:x=260:y=220,drawtext=text='Title 2':fontsize=40:fontcolor=white:x=260:y=300" \
   -target ntsc-dvd -aspect 4:3 -c:a ac3 -b:a 192k -ac 2 "$work/menu_bg.mpg"

# button highlight (yellow frame) and select (red frame) images, 4 colours, transparent elsewhere
ff -f lavfi -i "color=c=black@0.0:size=720x480,format=rgba" -frames:v 1 \
   -vf "drawbox=x=240:y=210:w=240:h=60:color=yellow@1.0:t=6,drawbox=x=240:y=290:w=240:h=60:color=yellow@1.0:t=6" "$work/hl.png"
ff -f lavfi -i "color=c=black@0.0:size=720x480,format=rgba" -frames:v 1 \
   -vf "drawbox=x=240:y=210:w=240:h=60:color=red@1.0:t=6,drawbox=x=240:y=290:w=240:h=60:color=red@1.0:t=6" "$work/sel.png"
cat > "$work/spu.xml" <<EOF
<subpictures format="NTSC"><stream>
  <spu start="00:00:00.00" end="00:00:00.00" highlight="$work/hl.png" select="$work/sel.png" force="yes">
    <button name="b1" x0="240" y0="210" x1="480" y1="270" down="b2" up="b2" />
    <button name="b2" x0="240" y0="290" x1="480" y1="350" down="b1" up="b1" />
  </spu>
</stream></subpictures>
EOF
spumux -m dvd -s 0 "$work/spu.xml" < "$work/menu_bg.mpg" > "$work/menu.mpg" 2>/dev/null

cat > "$work/dvd.xml" <<EOF
<dvdauthor dest="$work/disc">
  <vmgm>
    <fpc>jump menu 1;</fpc>
    <menus>
      <video format="ntsc" aspect="4:3" />
      <pgc entry="title">
        <button name="b1">jump title 1;</button>
        <button name="b2">jump title 2;</button>
        <vob file="$work/menu.mpg" pause="inf" />
      </pgc>
    </menus>
  </vmgm>
  <titleset>
    <titles>
      <video format="ntsc" aspect="4:3" />
      <pgc><vob file="$work/title1.mpg" /><post>call vmgm menu 1;</post></pgc>
      <pgc><vob file="$work/title2.mpg" /><post>call vmgm menu 1;</post></pgc>
    </titles>
  </titleset>
</dvdauthor>
EOF
VIDEO_FORMAT=NTSC dvdauthor -x "$work/dvd.xml" 2>/dev/null
genisoimage -quiet -dvd-video -udf -V NUANCE_MENU -o "$out" "$work/disc"
ls -l "$out"
