SUMMARY = "Kodi base configuration for the ROCK 2F"
DESCRIPTION = "Installs a minimal guisettings.xml (start on live TV, DRM PRIME \
hardware decoding, channel numbers from the playlist), CEC settings (keep the TV \
on when Kodi stops) and, when \
KODI_IPTV_M3U_URL is set, an IPTV Simple Client instance using that playlist. \
Display and audio output settings are left to Kodi: they depend on the TV."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

SRC_URI = " \
    file://guisettings.xml \
    file://cec_CEC_Adapter.xml \
    file://pvr.iptvsimple-instance-settings.xml.in \
"

# M3U playlist URL for IPTV Simple Client. Personal: set it in the build
# configuration (kas local_conf_header), not in this layer.
KODI_IPTV_M3U_URL ??= ""

S = "${WORKDIR}"

inherit allarch

KODI_USERDATA = "${ROOT_HOME}/.kodi/userdata"

python do_install() {
    import os

    workdir = d.getVar('WORKDIR')
    userdata = d.getVar('D') + d.getVar('KODI_USERDATA')
    url = d.getVar('KODI_IPTV_M3U_URL').strip()

    def write(path, text):
        os.makedirs(os.path.dirname(path), mode=0o755, exist_ok=True)
        with open(path, 'w') as f:
            f.write(text)
        os.chmod(path, 0o600)

    with open(os.path.join(workdir, 'guisettings.xml')) as f:
        write(os.path.join(userdata, 'guisettings.xml'), f.read())
    with open(os.path.join(workdir, 'cec_CEC_Adapter.xml')) as f:
        write(os.path.join(userdata, 'peripheral_data', 'cec_CEC_Adapter.xml'), f.read())

    if not url:
        bb.warn('KODI_IPTV_M3U_URL is empty: no IPTV Simple Client configuration installed')
        return
    with open(os.path.join(workdir, 'pvr.iptvsimple-instance-settings.xml.in')) as f:
        text = f.read()
    url = url.replace('&', '&amp;').replace('<', '&lt;').replace('>', '&gt;')
    write(os.path.join(userdata, 'addon_data', 'pvr.iptvsimple', 'instance-settings-1.xml'),
          text.replace('@KODI_IPTV_M3U_URL@', url))
}
do_install[vardeps] += "KODI_IPTV_M3U_URL"

FILES:${PN} = "${ROOT_HOME}/.kodi"
RDEPENDS:${PN} = "kodi-addon-pvr-iptvsimple-21"
