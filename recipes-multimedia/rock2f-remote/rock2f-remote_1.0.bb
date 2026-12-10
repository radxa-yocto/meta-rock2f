SUMMARY = "IR remote tables and per-TV selection"
DESCRIPTION = "ir-keytable tables for the LG and Samsung TV remotes, and a \
service that picks the table for the TV on HDMI (CEC vendor ID or EDID \
manufacturer): with working HDMI-CEC, IR only maps the keys the TV does not \
forward over CEC, so no key acts twice."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

SRC_URI = " \
    file://rock2f-remote-select \
    file://rock2f-remote-select.service \
    file://71-rock2f-remote.rules \
    file://lg_tv.toml \
    file://lg_tv_cec.toml \
    file://samsung_tv.toml \
    file://samsung_tv_cec.toml \
"

S = "${WORKDIR}"

inherit allarch systemd

SYSTEMD_SERVICE:${PN} = "rock2f-remote-select.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

do_install() {
    install -D -m 0755 ${S}/rock2f-remote-select ${D}${bindir}/rock2f-remote-select
    install -D -m 0644 ${S}/rock2f-remote-select.service \
        ${D}${systemd_system_unitdir}/rock2f-remote-select.service
    install -D -m 0644 ${S}/71-rock2f-remote.rules \
        ${D}${nonarch_base_libdir}/udev/rules.d/71-rock2f-remote.rules
    install -d ${D}${sysconfdir}/rc_keymaps
    install -m 0644 ${S}/lg_tv.toml ${S}/lg_tv_cec.toml \
        ${S}/samsung_tv.toml ${S}/samsung_tv_cec.toml ${D}${sysconfdir}/rc_keymaps/
}

FILES:${PN} += "${nonarch_base_libdir}/udev/rules.d"
RDEPENDS:${PN} = "ir-keytable v4l-utils"
