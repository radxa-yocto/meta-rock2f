# Latest Omega release instead of 21.4.6 (2024-05): many HLS live fixes
# (manifest update timing, live delay, AAC playback stops, repeated or
# frozen frames) that matter for the Italian IPTV channels.
PV = "21.5.26"
SRCREV = "23408503aa0330e5b731977f451bbacf32992e4f"

FILESEXTRAPATHS:prepend := "${THISDIR}/files:"
SRC_URI += "file://0001-hls-default-live-delay.patch"
