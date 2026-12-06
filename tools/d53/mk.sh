#!/bin/bash
set -e
cd /mnt/h/AscentAnalog-scratch/wt-plan-dual
mkdir -p build/d53/bin
gcc -O2 -Wall -Iengine -o build/d53/bin/rxbench tools/rxbench.c engine/ardsp.c engine/dma_tl.c engine/dma_tl4.c engine/aa_latdbg.c -lm
gcc -O2 -w -o build/d53/bin/rxfile engine/rxfile.c engine/ardsp.c engine/dma_tl.c engine/dma_tl4.c engine/aa_latdbg.c -lm
gcc -O2 -Wall -Iengine -o build/d53/bin/tl4test tools/tl4test.c engine/dma_tl4.c -lm
gcc -O2 -Wall -Iengine -DARDSP_DMA_PROF -o build/d53/bin/dmaperf tools/dmaperf.c engine/ardsp.c engine/dma_tl.c engine/dma_tl4.c engine/aa_latdbg.c -lm 2>&1 | grep -v "^$" | head -5 || true
echo built
