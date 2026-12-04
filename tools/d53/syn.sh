#!/bin/bash
# syn.sh CN [SEED]: the NTSC test pattern through three streams at C/N CN: zn (one chain, zero-copy level-3 schedule),
# s53 (mode 53 on the w53r schedule, chain B = chain A's data), d53 (mode 53, two chains: own noise, phase, DC).
# Per stream: dtl4 against the truth (k53cmp.py), the decode's pattern measures (patmeas), rxfile's stats.
cn=$1; sd=${2:-1}
W=/mnt/h/AscentAnalog-scratch/wt-plan-dual/build/d53; B=$W/bin; S=/mnt/d/Documents/Work/AscentAnalog/sessions
R=$S/2026-11-25/ls12.bin; PM=/mnt/h/AscentAnalog-scratch/dma16/dec/py/patmeas.py
T=$W/tmp; mkdir -p $T; cd $T; export TMPDIR=$T
for v in zn s53 d53; do
  N=${v}_${cn}_$sd
  case $v in
    zn)  [ -f $N.bin ] || env RXB_D53_SCHED=$W/zn.sched RXB_D53_L3=1 RXB_PAT=ntsc RXB_TRUTH=$N.k $B/rxbench syn $R $N.bin dma53 w $cn $sd > /dev/null 2>&1;;
    s53) [ -f $N.bin ] || env RXB_D53_SCHED=$W/w53r.sched RXB_D53_BSAME=1 RXB_PAT=ntsc RXB_TRUTH=$N.k $B/rxbench syn $R $N.bin dma53 w $cn $sd > /dev/null 2>&1;;
    d53) [ -f $N.bin ] || env RXB_D53_SCHED=$W/w53r.sched RXB_PAT=ntsc RXB_TRUTH=$N.k $B/rxbench syn $R $N.bin dma53 w $cn $sd 2>&1 | grep dma53;;
  esac
  $B/tl4test $N.bin $N.out > $N.tl4 2>&1
  K=$(python3 $W/k53cmp.py $N.k $N.out $N.bin 2>&1 | tail -1)
  rm -rf f_$N; mkdir -p f_$N
  /usr/bin/time -f "%U" -o $N.time env RX_FS=11.2e6 ARDSP_DMAW=1 RX_RAW=1 $B/rxfile $N.bin f_$N/x 30 2 > $N.rxf 2>&1
  P=$(python3 $PM f_$N/x ntsc 2>/dev/null)
  echo "$v cn $cn | $K | $P | cpu $(cat $N.time) s"
done
