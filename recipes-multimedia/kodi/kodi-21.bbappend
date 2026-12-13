require kodi-21-apache-archive.inc

# Kodi Omega does not build with these warnings promoted to errors by the
# scarthgap GCC.
TARGET_CXXFLAGS += "-Wno-error=deprecated-copy -Wno-error=nonnull-compare -Wno-attributes"

FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

# Retry atomic DRM while the TV brings up its HDMI input, instead of falling
# back to legacy DRM (no picture on the ROCK 2F)
SRC_URI += "file://0001-windowing-gbm-retry-atomic-DRM-until-a-connector-is-found.patch"
SRC_URI += "file://0002-activeae-keep-buffer-delay-signed.patch"
