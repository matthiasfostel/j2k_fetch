#!/bin/sh
# Regenerates the test files in this folder. Needs the OpenHTJ2K tools
# (open_htj2k_enc, open_htj2k_transcode) and OpenJPEG's opj_compress on PATH,
# and a PPM image as the first argument (the tests used a 256x256 RGB image).
set -e
img=${1:?usage: make_test_files.sh image.ppm}
cd "$(dirname "$0")"
# OpenHTJ2K, Part 1, three quality layers, no PLT or TLM
open_htj2k_enc -i "$img" -o lrcp_layers.j2k Cmodes=0 Corder=LRCP Clevels=5 -rate 0.5,1,2
open_htj2k_enc -i "$img" -o rlcp_layers.j2k Cmodes=0 Corder=RLCP Clevels=5 -rate 0.5,1,2
# OpenHTJ2K, four 128x128 tiles in a JP2 file; then transcoded to HTJ2K in RLCP
open_htj2k_enc -i "$img" -o lrcp_tiles.jp2 Cmodes=0 Corder=LRCP "Stiles={128,128}" -rate 0.5,1
open_htj2k_transcode -i lrcp_tiles.jp2 -o lrcp_tiles_ht.jph -layers keep -order RLCP
# OpenJPEG, with PLT and TLM
opj_compress -i "$img" -o opj_lrcp_plt_tlm.j2k -p LRCP -r 40,20,10 -n 6 -PLT -TLM
opj_compress -i "$img" -o opj_rlcp_plt.jp2 -p RLCP -r 40,20,10 -n 6 -PLT
opj_compress -i "$img" -o opj_lrcp_tiles_plt.j2k -p LRCP -r 40,20 -t 128,128 -PLT -TLM
# OpenJPEG, one tile-part per resolution
opj_compress -i "$img" -o opj_rlcp_tp_r.j2k -p RLCP -r 40,20,10 -n 6 -TP R -TLM
# An order that is refused
opj_compress -i "$img" -o opj_rpcl.j2k -p RPCL -r 80 -n 4
