#!/bin/sh
# SPDX-License-Identifier: GPL-3.0-or-later
# The checks of packaging/fpvos/BOX-TESTS.md part A that a script can make, on the box (fpvOS, AnalogAscention
# installed), as root, with HD running and someone watching the screen. No reboot, nothing flashed; every step ends
# in HD. About three minutes.
#   sh boxtest.sh 2>&1 | tee /root/boxtest-$(date +%Y%m%d-%H%M).log
CTL=${AA_CTLBIN:-/usr/sbin/analogascention-ctl}
pass=0 fail=0
ok() { if eval "$2"; then echo "PASS  $1"; pass=$((pass + 1)); else echo "FAIL  $1   [$2]"; fail=$((fail + 1)); fi; }
note() { echo "----  $*"; }
wait_for() { n=0; while ! eval "$1" && [ $n -lt "$2" ]; do sleep 1; n=$((n + 1)); done; eval "$1"; }
fwname() { cat /sys/module/arlink/parameters/fw_name 2> /dev/null; }
cfgname() { cat /sys/module/arlink/parameters/cfg_name 2> /dev/null; }
fwpath() { cat /sys/module/firmware_class/parameters/path 2> /dev/null; }
govs() { cat /sys/devices/system/cpu/cpufreq/policy*/scaling_governor 2> /dev/null | tr '\n' ' '; }
irqs() { for f in /proc/irq/[0-9]*/smp_affinity; do printf '%s=%s ' "${f%/smp_affinity}" "$(cat "$f")"; done; }
hd() { pidof kestrel-gnd > /dev/null; }
receiver() { pidof analogascention > /dev/null; }
mark() { [ -f /etc/analogascention.mode ]; }

note "fpvOS $(cat /etc/fpvos-version 2> /dev/null), radio image $(sha256sum /lib/firmware/analogascention.img 2> /dev/null | cut -c1-16)"
ok "installed: receiver, control script, start-up script, radio image" \
    '[ -x /usr/bin/analogascention ] && [ -x "$CTL" ] && [ -x /etc/init.d/S75analogascention ] && [ -f /lib/firmware/analogascention.img ]'
ok "no radio config of its own in /lib/firmware" '[ ! -e /lib/firmware/analogascention.json ]'
"$CTL" config; ok "the radio config can be made from the box's own" '"$CTL" config > /dev/null'
ok "HD is running" hd
ok "analog mode is not" '! receiver && ! mark'

# --- 1. start and stop ---------------------------------------------------------------------------------------
fw0=$(fwname) cfg0=$(cfgname) path0=$(fwpath) gov0=$(govs) irq0=$(irqs)
note "before: radio $fw0 + $cfg0, firmware path '$path0', governors $gov0"
k0=$(dmesg | wc -l)    # the kernel log's lines so far (only newer ones are looked at)
note "start (watch the screen: the HD picture goes, the analog receiver's start screen or picture comes)"
"$CTL" start; rc=$?
ok "start: exit 0" '[ $rc = 0 ]'
ok "start: the receiver runs" 'wait_for receiver 10'
ok "start: HD stopped" '! hd'
ok "start: the radio has the analog image and the made config" '[ "$(fwname)" = analogascention.img ] && [ "$(cfgname)" = analogascention.json ]'
ok "start: the driver uploaded both (dmesg)" 'dmesg | tail -n +$((k0 + 1)) | grep arlink | grep -q "and analogascention.json"'
ok "start: the config came from /run/analogascention/fw" '[ "$(fwpath)" = /run/analogascention/fw ] && [ -f /run/analogascention/fw/analogascention.json ]'
ok "start: governors performance" '[ -z "$(govs | tr " " "\n" | grep -v "^performance$" | grep .)" ]'
ok "start: start-up marker written" mark
"$CTL" status
note "30 s in analog mode (look: picture or snow, the menu opens with OK)"
sleep 30
ok "still running after 30 s" receiver
note "stop (watch: the HD picture comes back)"
"$CTL" stop; rc=$?
ok "stop: exit 0" '[ $rc = 0 ]'
ok "stop: the receiver is gone" '! receiver'
ok "stop: HD back within 60 s" 'wait_for hd 60'
ok "stop: the radio back on the HD firmware within 60 s" 'wait_for "[ \"\$(fwname)\" = \"$fw0\" ]" 60'
ok "stop: firmware path as before" '[ "$(fwpath)" = "$path0" ]'
ok "stop: governors as before" '[ "$(govs)" = "$gov0" ]'
ok "stop: interrupt affinities as before" '[ "$(irqs)" = "$irq0" ]'
ok "stop: marker removed" '! mark'
ok "stop: no state left in /run/analogascention" '[ -z "$(ls /run/analogascention 2> /dev/null | grep -v "^lock$")" ]'

# --- 2. a receiver that dies at once: three tries, then HD by itself -------------------------------------------
note "a receiver that dies at once (AA_BIN=/bin/false): the box must come back to HD by itself"
sleep 10    # HD settled
AA_BIN=/bin/false "$CTL" start
ok "crash: back to HD within 90 s" 'wait_for "hd && [ \"\$(fwname)\" = \"$fw0\" ]" 90'
ok "crash: the log says why" 'grep -q "three times" /var/log/analogascention.log'
ok "crash: marker removed" '! mark'

# --- 3. no HD config to make the radio config from: refused before HD is touched ---------------------------------
sleep 10
AA_CFG_SRC=/nonexistent "$CTL" start; rc=$?
ok "no HD config: refused" '[ $rc != 0 ]'
ok "no HD config: HD untouched" 'hd && [ "$(fwname)" = "$fw0" ]'
ok "no HD config: the reason in the log" 'grep -q "radio config: /nonexistent not found" /var/log/analogascention.log'

echo "==== $pass passed, $fail failed"
[ $fail = 0 ]
