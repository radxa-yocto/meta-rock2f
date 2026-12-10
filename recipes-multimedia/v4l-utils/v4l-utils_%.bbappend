# Load the default IR table (rock2f-remote: LG TV remote, all keys) on the IR
# receiver of the 40-pin header (driver gpio_ir_recv) when udev runs
# ir-keytable -a. rock2f-remote-select then picks the table for the TV.
do_install:append() {
    sed -i '0,/^\*/s//gpio_ir_recv\t*\t\t\tlg_tv.toml\n*/' ${D}${sysconfdir}/rc_maps.cfg
}
