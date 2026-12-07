#!/bin/sh
set -e

dir=/mnt/userdata/zxct-ims-start
current=$(nv get path_sh)
if [ "$current" = "$dir" ]; then
    nv set path_sh=/sbin
    nv save
    [ "$(nv get path_sh)" = /sbin ]
elif [ "$current" != /sbin ]; then
    script=$current/global.sh
    if [ -f "$script" ] && [ ! -L "$script" ] && grep -q '^# zxct-ims startup begin$' "$script"; then
        cp -p "$script" "$script.next"
        sed '/^# zxct-ims startup begin$/,/^# zxct-ims startup end$/d' "$script" > "$script.next"
        mv "$script.next" "$script"
    fi
fi
rmdir /tmp/zxct-ims-autostart 2>/dev/null || :
pid=$(cat /tmp/zxct-ims.pid 2>/dev/null) || pid=
case "$pid" in ''|*[!0-9]*) pid=0 ;; esac
if [ "$pid" -gt 1 ] &&
   ps | awk -v p="$pid" '$1 == p && $(NF-1) ~ /^\/(tmp|mnt\/userdata)\/zxct-ims$/ && $NF == "--daemon" { found = 1 } END { exit !found }'; then
    kill "$pid" 2>/dev/null || :
    i=0
    while [ -f /tmp/zxct-ims.pid ] && kill -0 "$pid" 2>/dev/null && [ "$i" -lt 10 ]; do
        sleep 1
        i=$(expr "$i" + 1)
    done
else
    pid=0
fi
legacy=/tmp/zxct-ims-index.html
if [ "$legacy" -ef /etc_ro/web/index.html ]; then
    umount /etc_ro/web/index.html 2>/dev/null || echo "Restart to restore the vendor home page."
fi
rm -f "$legacy" "$dir/webui.sh" "$dir/webui.js" "$dir/global.sh" "$dir/start.sh"
rm -f /mnt/userdata/zxct-ims.gz /mnt/userdata/zxct-ims /tmp/zxct-ims /tmp/zxct-ims.next
if [ "$pid" -le 1 ] || [ ! -f /tmp/zxct-ims.pid ] || ! kill -0 "$pid" 2>/dev/null; then
    rm -f "$dir/aka.state" "$dir/aka.state.tmp" /tmp/zxct-ims.status /tmp/zxct-ims.pid
    rmdir "$dir" 2>/dev/null || :
else
    echo "Restart to finish stopping the IMS service."
fi
echo "Startup entry and program removed."
