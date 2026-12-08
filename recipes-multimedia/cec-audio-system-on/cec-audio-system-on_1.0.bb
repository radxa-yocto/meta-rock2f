SUMMARY = "Turn on the CEC audio system at boot"
DESCRIPTION = "Once Kodi holds a CEC logical address, sends <System Audio Mode \
Request> to the audio system (logical address 5), so a soundbar turns on and \
takes the TV sound."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

SRC_URI = " \
    file://cec-audio-system-on \
    file://cec-audio-system-on.service \
"

S = "${WORKDIR}"

inherit allarch systemd

SYSTEMD_SERVICE:${PN} = "cec-audio-system-on.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_install() {
    install -D -m 0755 ${S}/cec-audio-system-on ${D}${bindir}/cec-audio-system-on
    install -D -m 0644 ${S}/cec-audio-system-on.service \
        ${D}${systemd_system_unitdir}/cec-audio-system-on.service
}

RDEPENDS:${PN} = "v4l-utils"
