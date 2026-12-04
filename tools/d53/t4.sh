#!/bin/bash
# oracle (truth k) decodes: the plan / stage alone on each synthetic stream
W=/mnt/h/AscentAnalog-scratch/wt-plan-dual/build/d53; PM=/mnt/h/AscentAnalog-scratch/dma16/dec/py/patmeas.py; cd $W/tmp
for N in ${@:-zn_20_1 s53_20_1}; do
  rm -rf o_$N; mkdir -p o_$N
  env RX_FS=11.2e6 ARDSP_DMAW=1 RX_RAW=1 ARDSP_DMAW_TRUTH=$N.k $W/bin/rxfile $N.bin o_$N/x 30 2 > o_$N.rxf 2>&1
  echo "$N oracle: $(grep ^lines o_$N.rxf) | $(python3 $PM o_$N/x ntsc 2>/dev/null | sed 's/mb=.*hue/hue/')"
done
