#!/bin/bash
# WSL: the DMA lab image (env XS_ARGS: xstamp.py options; OUT: subdirectory of img/). Sources: /root/dmas/var (DMA-stream variant 121c035b, read only) + fw/dlab.inc (+ fw/x_*.inc),
# tree /root/dmar/lab, full patch /root/dmar/tree/firmware, build in /root/dmar/wlab (reused), image + patch to img/.
set -e
H=/mnt/d/Documents/Work/AscentAnalog/sessions/2026-12-04/dmaradio
R=/mnt/d/Documents/Work/AscentAnalog/AnalogAscention/firmware
mkdir -p /root/dmar && cd /root/dmar
[ -d lab ] && mv lab lab.old.$$
cp -a /root/dmas/var lab
python3 $H/wsl/mklab.py /root/dmar/lab
mkdir -p tree/firmware && cp $R/build.sh $R/analogascention.img.sha256 tree/firmware/
(cd lab && git diff) > tree/firmware/open8030-analog.patch
L=/root/aa/pkgwork/o8030-fresh/.local
export AA_ZEPHYR=$L/zephyr AA_TOOLCHAIN=$L/tools/zephyr-sdk-1.0.1/riscv64-zephyr-elf AA_PYTHON=$L/zephyr-venv/bin/python OPEN8030_URL=/root/aa/pkgwork/o8030-fresh AA_NO_DOWNLOAD=1
t0=$(date +%s)
bash tree/firmware/build.sh /root/dmar/wlab > /root/dmar/wlab.log 2>&1 || true
echo "build $(( $(date +%s) - t0 )) s"; grep -E "error|warning" /root/dmar/wlab.log | grep -v "^--" | head -20; tail -2 /root/dmar/wlab.log
O=$H/img${OUT:+/$OUT}
mkdir -p $O
cp tree/firmware/analogascention.img $O/analogascention.img
cp tree/firmware/open8030-analog.patch $O/open8030-analog-dmalab-full.patch
cd $O && sha256sum analogascention.img > SHA256SUMS && cat SHA256SUMS
