SUMMARY = "LG Simplink (HDMI-CEC) diagnostic tool"
DESCRIPTION = "Claims a CEC logical address as the exclusive passthrough \
follower, answers the LG Simplink handshake the way libCEC does and logs every \
frame, to find out whether an LG TV forwards the number keys."
LICENSE = "MIT"
LIC_FILES_CHKSUM = "file://${COMMON_LICENSE_DIR}/MIT;md5=0835ade698e0bcf8506ecda2f7b4f302"

SRC_URI = "file://simplink-test.c"

S = "${WORKDIR}"

do_compile() {
    ${CC} ${CFLAGS} ${LDFLAGS} -std=gnu11 -Wall -Wextra \
        -o ${B}/simplink-test ${S}/simplink-test.c
}

do_install() {
    install -D -m 0755 ${B}/simplink-test ${D}${bindir}/simplink-test
}
