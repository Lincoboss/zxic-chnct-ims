#!/bin/sh
set -e

dir=/mnt/userdata/zxct-ims-start
smsims=/mnt/userdata/smsims
current=$(nv get path_sh)
[ -x /mnt/userdata/zxct-ims ] || [ -f /mnt/userdata/zxct-ims.gz ]
mkdir -p "$dir"
(umask 077; mkdir -p "$smsims")
cp "$(dirname "$0")/start.sh" "$dir/start.sh.next"
chmod 700 "$dir/start.sh.next"
mv "$dir/start.sh.next" "$dir/start.sh"
if [ "$current" = /sbin ] || [ "$current" = "$dir" ]; then
    cp "$(dirname "$0")/global.sh" "$dir/global.sh.next"
    chmod 700 "$dir/global.sh.next"
    mv "$dir/global.sh.next" "$dir/global.sh"
    nv set "path_sh=$dir"
    [ "$(nv get path_sh)" = "$dir" ]
else
    script=$current/global.sh
    [ -f "$script" ] && [ ! -L "$script" ] && [ -w "$script" ]
    cp -p "$script" "$script.next"
    sed '/^# zxct-ims startup begin$/,/^# zxct-ims startup end$/d' "$script" > "$script.clean"
    { head -n 1 "$script.clean"; cat "$(dirname "$0")/hook.sh"; sed '1d' "$script.clean"; } > "$script.next"
    rm -f "$script.clean"
    mv "$script.next" "$script"
fi
if [ "$(nv get need_support_sms)" = no ]; then
    nv set need_support_sms=yes
    [ "$(nv get need_support_sms)" = yes ]
fi
# Some firmware versions read the device SMS quota from this key with no default.
if grep -q sms_nv_capability /lib/libzte_pbm.so 2>/dev/null &&
   capacity=$(nv get sms_nv_capability); then
    case "$capacity" in
        ''|0)
            nv set sms_nv_capability=100
            [ "$(nv get sms_nv_capability)" = 100 ]
            echo "Restored the device SMS capacity to 100."
            ;;
    esac
fi
nv save
sync
if [ -f /tmp/zxct-ims-index.html ]; then
    (
        if [ -f /mnt/userdata/zxct-ims.gz ]; then
            repair_dir=/tmp/zxct-ims-repair.$$
            (umask 077; mkdir "$repair_dir") || exit 1
            repair=$repair_dir/zxct-ims
            trap 'rm -f "$repair"; rmdir "$repair_dir"' 0
            gunzip -c /mnt/userdata/zxct-ims.gz > "$repair" && chmod 700 "$repair" || exit 1
        else
            repair=/mnt/userdata/zxct-ims
        fi
        "$repair" --restore-vendor-web
    ) || exit 1
fi
echo "Startup entry installed; it will run after the next reboot."
