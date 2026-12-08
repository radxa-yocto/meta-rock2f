FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

# meta-kodi ships the service disabled (SYSTEMD_AUTO_ENABLE:${PN} ?= "disable");
# a setting keyed on the package name does not override that key. Start Kodi
# at boot.
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

SRC_URI += "file://kodi-gbm-rock2f.conf file://kodi-check-display file://80-rock2f-kodi.preset"

do_install:append() {
    if [ "${KODI_SERVICE}" = "kodi-gbm.service" ]; then
        install -D -m 0644 ${WORKDIR}/kodi-gbm-rock2f.conf \
            ${D}${systemd_system_unitdir}/kodi-gbm.service.d/rock2f.conf
        install -D -m 0755 ${WORKDIR}/kodi-check-display ${D}${bindir}/kodi-check-display
        install -D -m 0644 ${WORKDIR}/80-rock2f-kodi.preset \
            ${D}${systemd_unitdir}/system-preset/80-rock2f-kodi.preset
    fi
}

FILES:${PN} += "${systemd_system_unitdir}/kodi-gbm.service.d ${bindir}/kodi-check-display \
                 ${systemd_unitdir}/system-preset/80-rock2f-kodi.preset"
