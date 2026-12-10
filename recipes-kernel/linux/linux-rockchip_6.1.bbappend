FILESEXTRAPATHS:prepend := "${THISDIR}/linux-rockchip:"

SRC_URI = " \
    git://github.com/radxa-yocto/linux-rockchip.git;protocol=https;branch=rk-6.1-rkr7.2_gfabiano;depth=1; \
    file://${THISDIR}/files/cgroups.cfg \
    file://kodi-custom.cfg \
    file://ir.cfg \
"

PATCHPATH := "${THISDIR}/${BPN}"

LIC_FILES_CHKSUM = "file://COPYING;md5=6bc538ed5bd9a7fc9398086aedcd7e46"

KERNEL_VERSION_SANITY_SKIP = "1"
LINUX_VERSION ?= "6.1"

SRC_URI:append = " ${@bb.utils.contains('IMAGE_FSTYPES', 'ext4', \
		   'file://${THISDIR}/files/ext4.cfg', \
		   '', \
		   d)}"

EXTRA_OEMAKE += "KCFLAGS=-Wno-error"

# The Rockchip boot image step (scripts/mkimg) runs "python3". Use Yocto's
# python3-native: kernel.bbclass puts the native sysroot on LD_LIBRARY_PATH,
# and the host python3 (Ubuntu 22.04 with 2026 updates) needs a newer libexpat
# than expat-native ("undefined symbol: XML_SetHashSalt16Bytes").
inherit python3native
