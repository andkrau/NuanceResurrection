#!/bin/sh
# Authors a small NTSC DVD-Video test disc (no CSS): a 30 s test pattern with
# a running timecode and a 1 kHz AC-3 tone, one title, no menus.
#   ./make-test-dvd.sh OUT.iso
set -e
out=${1:-test-dvd.iso}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

ffmpeg -loglevel error -y \
  -f lavfi -i "testsrc2=size=720x480:rate=30000/1001:duration=30" \
  -f lavfi -i "sine=frequency=1000:sample_rate=48000:duration=30" \
  -vf "drawtext=text='%{pts\\:hms}':fontsize=48:fontcolor=white:box=1:boxcolor=black@0.6:x=40:y=40" \
  -target ntsc-dvd -aspect 4:3 -c:a ac3 -b:a 192k -ac 2 "$work/title.mpg"

cat > "$work/dvd.xml" <<EOF
<dvdauthor dest="$work/disc">
  <vmgm />
  <titleset>
    <titles>
      <video format="ntsc" aspect="4:3" />
      <pgc>
        <vob file="$work/title.mpg" chapters="0,0:10,0:20" />
      </pgc>
    </titles>
  </titleset>
</dvdauthor>
EOF
VIDEO_FORMAT=NTSC dvdauthor -x "$work/dvd.xml" 2>/dev/null
genisoimage -quiet -dvd-video -udf -V NUANCE_TEST -o "$out" "$work/disc"
ls -l "$out"
