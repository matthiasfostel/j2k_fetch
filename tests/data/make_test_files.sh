#!/bin/sh
# Regenerates the test files in this folder. Needs the OpenHTJ2K tools
# (open_htj2k_enc, open_htj2k_transcode) and OpenJPEG's opj_compress on PATH,
# and a PPM image as the first argument (the tests used a 256x256 RGB image);
# optional: a 512x512 PPM and a 128x128 RGBA raw file (see the end).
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
# lrcp_layers.j2k with the main header's COD repeated in the tile-part header
# (refused by the packet walk; kept whole by unreduced_fallback)
python3 - <<'PY'
d = open('lrcp_layers.j2k', 'rb').read()
i, cod = 2, None
while True:
    m, n = int.from_bytes(d[i:i + 2], 'big'), int.from_bytes(d[i + 2:i + 4], 'big')
    if m == 0xFF52: cod = d[i:i + 2 + n]
    if m == 0xFF90: break
    i += 2 + n
lsot, psot = int.from_bytes(d[i + 2:i + 4], 'big'), int.from_bytes(d[i + 6:i + 10], 'big')
out = bytearray(d[:i + 2 + lsot]) + cod + d[i + 2 + lsot:]
if psot: out[i + 6:i + 10] = (psot + len(cod)).to_bytes(4, 'big')
open('tilepart_cod.j2k', 'wb').write(out)
PY
# Coding variants for the packet walk (OpenJPEG)
opj_compress -i "$img" -o lrcp_allmodes.j2k -p LRCP -r 40,20,10 -n 6 -M 63
opj_compress -i "$img" -o lrcp_sop_eph.j2k -p LRCP -r 40,20,10 -n 6 -SOP -EPH
opj_compress -i "$img" -o lrcp_precincts.j2k -p LRCP -r 40,20,10 -n 6 -c "[64,64],[32,32],[32,32]"
opj_compress -i "$img" -o rlcp_tiles_odd.j2k -p RLCP -r 30,10 -n 4 -t 96,80
opj_compress -i "$img" -o lrcp_subsampled.j2k -p LRCP -r 40,20 -n 4 -s 2,2
opj_compress -i "$img" -o lrcp_tile_offset.j2k -p LRCP -r 30,10 -n 3 -t 64,64 -T 8,8 -d 9,9
# Seven layers, 9/7, as on the asset CDN; the second image is 512x512
# (the tests used a smooth pattern with noise)
img512=${2:-}
if [ -n "$img512" ]; then
  opj_compress -i "$img512" -o lrcp_7layers_512.j2k -p LRCP -I -n 6 -r 256,128,64,32,16,12,8
  opj_compress -i "$img512" -o lrcp_7layers_512_plt.j2k -p LRCP -I -n 6 -r 256,128,64,32,16,12,8 -PLT
fi
# Four components (RGBA), from 128x128x4 raw bytes as a third argument
rgba=${3:-}
if [ -n "$rgba" ]; then
  opj_compress -i "$rgba" -F 128,128,4,8,u -o rgba_lrcp.j2k -p LRCP -n 6 -r 30,10,4
fi
# The Second Life viewer's layer sizes (Kakadu, see layer_ladder()): 512x512 RGB
# gives 600, 2000, 8000, 32000 and 98304 bytes; OpenHTJ2K's -rate is in bits per
# pixel (bytes * 8 / 262144). The tests used the astronaut photo with noise.
if [ -n "$img512" ]; then
  open_htj2k_enc -i "$img512" -o sl_ladder_512.j2k Cmodes=0 Corder=LRCP Clevels=5 \
    -rate 0.018311,0.061035,0.24414,0.97656,3.0
fi
# The same for RGBA 256x256 (600, 2000, 8000, 32000, 32768: the last layer is a
# sliver), with OpenJPEG from 256x256x4 raw bytes as a fourth argument (the tests
# used the photo with a checkerboard alpha); -r is 256*256*4 / bytes.
rgba256=${4:-}
if [ -n "$rgba256" ]; then
  opj_compress -i "$rgba256" -F 256,256,4,8,u -o sl_ladder_rgba_256.j2k -p LRCP -I -n 6 \
    -r 436.9,131.07,32.768,8.192,8
fi
