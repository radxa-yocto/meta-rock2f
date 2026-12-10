SUMMARY = "AIC8800 USB Wi-Fi and Bluetooth drivers and firmware"
DESCRIPTION = "Out-of-tree AIC8800 USB drivers (aic_load_fw, aic8800_fdrv, \
aic_btusb) and their firmware, from Radxa's aic8800 package, with the \
package's own patch series (kernel build fixes, firmware path, USB IDs)."
HOMEPAGE = "https://github.com/radxa-pkg/aic8800"
SECTION = "kernel/modules"

# Packaging is GPL-3+, the drivers and firmware under src/ are GPL-2
# (see debian/copyright).
LICENSE = "GPL-2.0-only & GPL-3.0-or-later"
LIC_FILES_CHKSUM = " \
    file://LICENSE;md5=1ebbd3e34237af26da5dc08a4e440464 \
    file://debian/copyright;md5=ccd22839cbff32b2bbe9a6ec05d11739 \
"

SRC_URI = "git://github.com/radxa-pkg/aic8800.git;protocol=https;branch=main"
SRCREV = "09e8436256e4797706a4b87d30f54ec0ace2a8dd"
PV = "5.0+git"

S = "${WORKDIR}/git"

inherit module

AIC_USB = "${S}/src/USB/driver_fw"
AIC_MODULE_DIRS = "drivers/aic8800 drivers/aic_btusb"

# Same steps as the Debian package: two sources have CRLF line endings that
# the patches do not expect (.github/local/Makefile.local runs dos2unix),
# then debian/patches/series is applied in order with no fuzz.
do_aic_patch() {
    cd ${S}
    sed -i 's/\r$//' \
        src/USB/driver_fw/drivers/aic8800/aic_load_fw/aicbluetooth.c \
        src/USB/driver_fw/drivers/aic8800/aic_load_fw/aic_bluetooth_main.c
    while read -r p; do
        case "$p" in ''|\#*) continue ;; esac
        bbnote "aic8800: applying $p"
        patch -p1 -F0 --no-backup-if-mismatch < debian/patches/$p
    done < debian/patches/series
}
addtask aic_patch after do_unpack before do_patch

do_compile() {
    unset CFLAGS CPPFLAGS CXXFLAGS LDFLAGS
    for d in ${AIC_MODULE_DIRS}; do
        oe_runmake -C ${STAGING_KERNEL_DIR} M=${AIC_USB}/$d \
            O=${STAGING_KERNEL_BUILDDIR} \
            KERNEL_VERSION=${KERNEL_VERSION} \
            CC="${KERNEL_CC}" LD="${KERNEL_LD}" AR="${KERNEL_AR}" \
            OBJCOPY="${KERNEL_OBJCOPY}" STRIP="${KERNEL_STRIP}" \
            ${KERNEL_EXTRA_ARGS} modules
    done
}

do_install() {
    moddir=${D}${nonarch_base_libdir}/modules/${KERNEL_VERSION}/updates/aic8800
    install -d $moddir
    install -m 0644 \
        ${AIC_USB}/drivers/aic8800/aic_load_fw/aic_load_fw.ko \
        ${AIC_USB}/drivers/aic8800/aic8800_fdrv/aic8800_fdrv.ko \
        ${AIC_USB}/drivers/aic_btusb/aic_btusb.ko \
        $moddir/

    # The patched drivers look for /lib/firmware/aic8800_fw/USB/<chip>/
    fwdir=${D}${nonarch_base_libdir}/firmware/aic8800_fw/USB
    install -d $fwdir
    cp -r ${AIC_USB}/fw/aic8800D80 $fwdir/
}

PACKAGES += "${PN}-firmware"
FILES:${PN}-firmware = "${nonarch_base_libdir}/firmware/aic8800_fw"
RDEPENDS:${PN} += "${PN}-firmware"
