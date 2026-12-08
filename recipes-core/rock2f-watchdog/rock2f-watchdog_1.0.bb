SUMMARY = "Let systemd feed the hardware watchdog"
DESCRIPTION = "systemd starts the hardware watchdog at boot and feeds it, so \
a hung system (kernel or user space) resets after about 10 s."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

SRC_URI = "file://10-watchdog.conf"

S = "${WORKDIR}"

inherit allarch

do_install() {
    install -D -m 0644 ${S}/10-watchdog.conf \
        ${D}${systemd_unitdir}/system.conf.d/10-watchdog.conf
}

FILES:${PN} = "${systemd_unitdir}/system.conf.d"
