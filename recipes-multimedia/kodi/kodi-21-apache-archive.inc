# kodi-21.inc fetches Apache commons from dlcdn.apache.org, which keeps only
# the latest release of each project: older versions return 404 as soon as a
# new one is out. Fetch pinned versions from archive.apache.org instead.
#
# These jars are used only at build time, by the Groovy code generator for the
# Python add-on bindings.

DLCDN_COMMONS = " \
    https://dlcdn.apache.org/commons/lang/binaries/commons-lang3-${PV_commons-lang3}-bin.tar.gz;name=commons-lang \
    https://dlcdn.apache.org/commons/text/binaries/commons-text-${PV_commons-text}-bin.tar.gz;name=commons-text \
"
SRC_URI:remove = "${DLCDN_COMMONS}"

PV_commons-lang3 = "3.20.0"
PV_commons-text = "1.15.0"

SRC_URI += " \
    https://archive.apache.org/dist/commons/lang/binaries/commons-lang3-${PV_commons-lang3}-bin.tar.gz;name=commons-lang \
    https://archive.apache.org/dist/commons/text/binaries/commons-text-${PV_commons-text}-bin.tar.gz;name=commons-text \
"
SRC_URI[commons-lang.sha256sum] = "a77875dbc8b7b687e49d914cf00cf7237a548f4163c2a64565b3da999d8b024f"
SRC_URI[commons-text.sha256sum] = "af36d019def06a31b4d5accf60b13c4de817ec8569af1ffb410eb5ab16b39721"
