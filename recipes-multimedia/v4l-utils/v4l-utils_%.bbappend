FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

SRC_URI += "file://lg_tv.toml"

# Load the LG TV remote table on the IR receiver of the 40-pin header
# (gpio-ir-receiver, driver gpio_ir_recv) when udev runs ir-keytable -a
do_install:append() {
    install -d ${D}${sysconfdir}/rc_keymaps
    install -m 0644 ${WORKDIR}/lg_tv.toml ${D}${sysconfdir}/rc_keymaps/
    sed -i '0,/^\*/s//gpio_ir_recv\t*\t\t\tlg_tv.toml\n*/' ${D}${sysconfdir}/rc_maps.cfg
}
