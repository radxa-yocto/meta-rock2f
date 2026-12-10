# Newer Rockchip RK3528 blobs from Radxa's rkbin (develop-v2026.09):
#   DDR init v1.10 -> v1.14 (v1.12 fixes LPDDR4/4X CA training that could
#   randomly time out), SPL v1.05 -> v1.07, BL31 v1.17 -> v1.21,
#   BL32 (OP-TEE) v1.05 -> v1.09.
# See doc/release/RK3528_EN.md in rkbin.
SRC_URI:remove = "git://github.com/radxa/rkbin.git;protocol=https;branch=develop-v2024.10;name=rkbin;destsuffix=rkbin;"
SRC_URI:append = " git://github.com/radxa/rkbin.git;protocol=https;branch=develop-v2026.09;name=rkbin;destsuffix=rkbin;"
SRCREV_rkbin = "8efe6c8de4f8ca0d81b8305427ec7a3692ad20c1"
