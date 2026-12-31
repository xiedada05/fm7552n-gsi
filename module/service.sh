#!/system/bin/sh
# /dev/fm is created as media:media 0660 by /vendor/etc/ueventd.rc.
# The FMRadio app runs as system (uid 1000), so open up DAC access.
# SELinux access is already allowed by stock vendor policy (system_app -> fm_device).
i=0
while [ ! -e /dev/fm ] && [ $i -lt 30 ]; do
    sleep 1
    i=$((i + 1))
done
if [ -e /dev/fm ]; then
    chmod 0666 /dev/fm
fi
