#!/bin/sh
# on the VRX: one lab stream image ($1 = s1024 | s4094 | n4094, in /root/aadr/img_$1): radio started with it (aaidle),
# then code 3 (LO 5739, mode 31) 2 s with samples, code 4 (LO 5737) 2 s with samples, code 4 10 s headers only with
# engine-like requests (gain POKE every 10 ms, PEEK every 3 s). Files /tmp/aadr_$1_*.bin (pull, then clean_tmp.sh).
V=$1; R=/root/aadr/aadmarec2
sh /root/aadr/start_lab.sh /root/aadr/img_$V > /tmp/aadr_$V.txt 2>&1
chmod +x $R
$R -m 31 -b 3 -g 85 -f 5739000 -t 2 -M 40 -o /tmp/aadr_${V}_n3.bin -q >> /tmp/aadr_$V.txt 2>&1
$R -m 29 -b 4 -g 85 -f 5737000 -t 2 -M 40 -o /tmp/aadr_${V}_w4.bin -q >> /tmp/aadr_$V.txt 2>&1
$R -m 29 -b 4 -g 85 -f 5737000 -t 10 -H -P 10 -K 3000 -o /tmp/aadr_${V}_h4.bin -q >> /tmp/aadr_$V.txt 2>&1
grep -E "OK|FAIL|radio fw|STREAM|SUMMARY|lo |code|gain" /tmp/aadr_$V.txt | cut -c1-300
ls -la /tmp/aadr_${V}_*.bin
