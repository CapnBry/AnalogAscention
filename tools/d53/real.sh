#!/bin/bash
# real.sh: decode the dd2 recordings (base = plan-dual's start 2876820, d53 = the prototype); stats + CPU
W=/mnt/h/AscentAnalog-scratch/wt-plan-dual/build; R=/mnt/h/AscentAnalog-scratch/dualdma/rec; T=$W/d53/tmp; cd $T
for r in d51g40 d53g40 d53g20 c53 d53all; do
 for b in base d53; do
  mkdir -p r_${r}_$b
  /usr/bin/time -f "%U" -o r_$r.$b.time env RX_FS=11.2e6 ARDSP_DMAW=1 $W/$b/bin/rxfile $R/aadual_$r.bin r_${r}_$b/x 12 2 > r_$r.$b.rxf 2>&1
  echo "$r $b: $(grep -E '^lines' r_$r.$b.rxf) | cpu $(cat r_$r.$b.time) s | $(grep -c fade r_$r.$b.rxf) fades"
 done
done
