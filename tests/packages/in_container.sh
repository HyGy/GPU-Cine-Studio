#!/bin/bash
# Runs inside a fresh container: installs the package, starts the program without a
# graphics card and says whether it came up. Usage: in_container.sh deb|appimage
export DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8
apt-get update -qq || exit 2
# what every desktop has
apt-get install -y -qq --no-install-recommends xvfb imagemagick openbox dbus python3 fonts-dejavu-core libgl1 libegl1 libopengl0 libgl1-mesa-dri libfontconfig1 libx11-xcb1 libxkbcommon-x11-0 \
    libxcb-cursor0 libxcb-icccm4 libxcb-keysyms1 libxcb-shape0 libxcb-xinerama0 libxcb-xkb1 libpulse0 libgbm1 libva2 libva-drm2 libva-x11-2 libvulkan1 file > /tmp/base.log 2>&1 || { tail -5 /tmp/base.log; exit 2; }
id 1000 >/dev/null 2>&1 && usermod -l tester -d /home/tester -m "$(id -nu 1000)" || useradd -u 1000 -m tester
# what the package recommends: the codecs of the distribution
apt-get install -y -qq --no-install-recommends gstreamer1.0-libav gstreamer1.0-plugins-ugly > /tmp/codecs.log 2>&1 || exit 2
if [ "$1" = deb ]; then
    apt-get install -y -qq --no-install-recommends /pkg/*.deb > /tmp/deb.log 2>&1 || { tail -15 /tmp/deb.log; echo "FAIL: does not install"; exit 1; }
    BIN=/usr/bin/gpu-cine-studio; TREE=/usr/lib/gpu-cine-studio
else
    cp /pkg/*.AppImage /tmp/app; chmod +x /tmp/app; (cd /home/tester && /tmp/app --appimage-extract > /dev/null); chown -R tester /home/tester/squashfs-root
    TREE=/home/tester/squashfs-root; BIN=$TREE/AppRun
fi
echo "== files that miss a library"
find $TREE -type f \( -name '*.so*' -o -perm -u+x \) | while read -r f; do
    LD_LIBRARY_PATH=$TREE/usr/lib:$TREE/usr/lib/gpu-cine-studio/whisper ldd "$f" 2>/dev/null | grep "not found" | sed "s|^|${f##*/}:|"; done | sort -u | head -40
su tester -c "cd; mkdir -p /tmp/rt; chmod 700 /tmp/rt; export XDG_RUNTIME_DIR=/tmp/rt GCS_CRASH_NO_CORE=1; export DISPLAY=:50; Xvfb :50 -screen 0 1600x900x24 >/dev/null 2>&1 & sleep 1; export DISPLAY=:50 GCS_TEST_API=1 GCS_TEST_API_SOCKET=/out/$1.sock; openbox >/dev/null 2>&1 & sleep 1; dbus-run-session -- $BIN > /tmp/app.log 2>&1 & for i in \$(seq 60); do [ -S /out/$1.sock ] && break; sleep 1; done; sleep 4; import -window root /out/$1.png"
echo "== running: $(pgrep -f usr/bin/gpu-cine-studio | wc -l), test API: $([ -S /out/$1.sock ] && echo yes || echo NO)"
echo "== messages"; grep -iE "error|fail|cannot|not installed|unavailable|no such|crash" /tmp/app.log | sort | uniq -c | head -20
grep -hE "^([0-9:.]+ )?((Package|System|Mode|Video output|GStreamer|Qt):|CodecCheck)" /home/tester/.config/gpu-cine-studio/logs/*.txt
cp /tmp/app.log /out/$1.log; chmod a+rw /out/*
# then the test on the host drives it through the socket until it writes /out/$1.done
for i in $(seq 120); do [ -e "/out/$1.done" ] && break; sleep 1; done
cp /tmp/app.log "/out/$1.log"
grep -E "TypeError|ReferenceError|unavailable|not installed|=== GPU Cine Studio crashed" /tmp/app.log | sort | uniq -c
