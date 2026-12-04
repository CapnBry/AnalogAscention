#!/bin/sh
# on the VRX: radio with the DMA lab image from /root/aadr/img (or the directory given as $1) (RAM-loaded by analogascention-ctl as usual), no
# receiver (aaidle holds its place), so that aalab can run. Undo: sh /root/aaset/go.sh (the owner's start).
IMG=${1:-/root/aadr/img}
cd $IMG && sha256sum -c SHA256SUMS || exit 1
chmod +x /root/aadr/aaidle /root/aadr/aalab
rm -f /tmp/aaidle.stop
export AA_MARK=/root/chainb/mode.mark
sh /root/chainb/clean_stop.sh > /tmp/aadr_stop.out 2>&1
tail -n 2 /tmp/aadr_stop.out
AA_BIN=/root/aadr/aaidle AA_FWDIR=$IMG /root/chainb/analogascention-ctl start > /tmp/aadr_start.out 2>&1
sleep 2
tail -n 3 /tmp/aadr_start.out
echo "radio fw: $(cat /sys/module/arlink/parameters/fw_name)"
ps | grep -v grep | grep -E "aaidle|analogascention"
