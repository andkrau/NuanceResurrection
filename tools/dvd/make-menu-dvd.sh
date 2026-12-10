#!/bin/sh
# Authors an NTSC DVD-Video test disc (no CSS) with a menu: two buttons, "Title 1" (colour bars
# with a timecode) and "Title 2" (SMPTE bars with a timecode), each 20 s with a 1 kHz / 440 Hz
# AC-3 tone. The menu loops; selecting a button plays its title, which returns to the menu. The
# menu's buttons are outlined by its subpicture (yellow when highlighted, red when activated), and
# each title has a subtitle stream (on by default): "Subtitle N.1" from 2 s to 8 s, "Subtitle N.2"
# from 10 s to 16 s, white with a black outline.
#   ./make-menu-dvd.sh OUT.iso
# Needs ffmpeg, ImageMagick, dvdauthor (spumux) and genisoimage.
set -e
out=${1:-menu-dvd.iso}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

ff() { ffmpeg -loglevel error -y "$@"; }

# a 720x480 subpicture image: transparent, at most 3 more colours, no antialiasing
spuimage() { magick -size 720x480 xc:none +antialias "$@"; }

# subtitles: one stream for each title
subtitles() {
  n=$1
  spuimage -font DejaVu-Sans-Bold -pointsize 40 -fill white -stroke black -strokewidth 2 \
    -gravity south -annotate +0+50 "Subtitle $n.1" "$work/sub$n-1.png"
  spuimage -font DejaVu-Sans-Bold -pointsize 40 -fill white -stroke black -strokewidth 2 \
    -gravity south -annotate +0+50 "Subtitle $n.2" "$work/sub$n-2.png"
  cat > "$work/sub$n.xml" <<EOF
<subpictures format="NTSC"><stream>
  <spu start="00:00:02.00" end="00:00:08.00" image="$work/sub$n-1.png" />
  <spu start="00:00:10.00" end="00:00:16.00" image="$work/sub$n-2.png" />
</stream></subpictures>
EOF
  spumux -m dvd -s 0 "$work/sub$n.xml" < "$work/title$n-av.mpg" > "$work/title$n.mpg" 2>/dev/null
}

ff -f lavfi -i "testsrc2=size=720x480:rate=30000/1001:duration=20" \
   -f lavfi -i "sine=frequency=1000:sample_rate=48000:duration=20" \
   -vf "drawtext=text='TITLE 1  %{pts\\:hms}':fontsize=40:fontcolor=white:box=1:boxcolor=black@0.6:x=40:y=40" \
   -target ntsc-dvd -aspect 4:3 -c:a ac3 -b:a 192k -ac 2 "$work/title1-av.mpg"
ff -f lavfi -i "smptebars=size=720x480:rate=30000/1001:duration=20" \
   -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=20" \
   -vf "drawtext=text='TITLE 2  %{pts\\:hms}':fontsize=40:fontcolor=white:box=1:boxcolor=black@0.6:x=40:y=40" \
   -target ntsc-dvd -aspect 4:3 -c:a ac3 -b:a 192k -ac 2 "$work/title2-av.mpg"
subtitles 1
subtitles 2

# menu background: dark blue with two labels
ff -f lavfi -i "color=c=0x102050:size=720x480:rate=30000/1001:duration=4" \
   -f lavfi -i "anullsrc=r=48000:cl=stereo" -t 4 \
   -vf "drawtext=text='NUANCE MENU TEST':fontsize=44:fontcolor=white:x=(w-tw)/2:y=80,drawtext=text='Title 1':fontsize=40:fontcolor=white:x=290:y=220,drawtext=text='Title 2':fontsize=40:fontcolor=white:x=290:y=300" \
   -target ntsc-dvd -aspect 4:3 -c:a ac3 -b:a 192k -ac 2 "$work/menu_bg.mpg"

# button frames: yellow when highlighted, red when activated
spuimage -fill none -stroke yellow -strokewidth 6 \
  -draw "rectangle 243,213 476,266" -draw "rectangle 243,293 476,346" "$work/hl.png"
spuimage -fill none -stroke red -strokewidth 6 \
  -draw "rectangle 243,213 476,266" -draw "rectangle 243,293 476,346" "$work/sel.png"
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
      <subpicture lang="en" />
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
      <subpicture lang="en" />
      <pgc>
        <pre>subtitle = 64;</pre>
        <vob file="$work/title1.mpg" />
        <post>call vmgm menu 1;</post>
      </pgc>
      <pgc>
        <pre>subtitle = 64;</pre>
        <vob file="$work/title2.mpg" />
        <post>call vmgm menu 1;</post>
      </pgc>
    </titles>
  </titleset>
</dvdauthor>
EOF
VIDEO_FORMAT=NTSC dvdauthor -x "$work/dvd.xml" 2>/dev/null
genisoimage -quiet -dvd-video -udf -V NUANCE_MENU -o "$out" "$work/disc"
ls -l "$out"
