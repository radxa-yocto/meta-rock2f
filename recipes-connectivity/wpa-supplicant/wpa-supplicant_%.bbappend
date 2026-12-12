FILESEXTRAPATHS:prepend := "${THISDIR}/files:"

SRC_URI += "file://wpa_supplicant-wlan0.conf.in"

# Abilitiamo il servizio di sistema per wlan0
inherit systemd
SYSTEMD_SERVICE:${PN}:append = " wpa_supplicant@wlan0.service"
SYSTEMD_AUTO_ENABLE:${PN} = "enable"

# Banda Wi-Fi: "" = tutte, "2.4" = solo 2,4 GHz (canali 1-13),
# "5" = solo 5 GHz. Utile quando l'access point usa lo stesso SSID su
# entrambe le bande e la scheda si aggancia a quella sbagliata.
WIFI_BAND ??= ""

def wifi_freq_list(d):
    band = d.getVar('WIFI_BAND') or ''
    if band == '':
        return ''
    if band == '2.4':
        freqs = range(2412, 2473, 5)
    elif band == '5':
        freqs = list(range(5180, 5321, 20)) + list(range(5500, 5701, 20))
    else:
        bb.fatal('WIFI_BAND must be "", "2.4" or "5", not "%s"' % band)
    return '    freq_list=' + ' '.join(str(f) for f in freqs)

WIFI_FREQ_LIST = "${@wifi_freq_list(d)}"

do_compile:append() {
    # Banda non forzata: niente riga freq_list
    if [ -n "${WIFI_FREQ_LIST}" ]; then
        freq="s/^@FREQ_LIST@\$/${WIFI_FREQ_LIST}/"
    else
        freq="/^@FREQ_LIST@\$/d"
    fi
    # Sostituzione testuale dei segnaposto con le variabili Yocto
    sed -e "s/@SSID@/${WIFI_SSID}/g" \
        -e "s/@PASSWORD@/${WIFI_PASSWORD}/g" \
        -e "$freq" \
        ${WORKDIR}/wpa_supplicant-wlan0.conf.in > ${WORKDIR}/wpa_supplicant-wlan0.conf
}

do_install:append() {
    # Creiamo la cartella di destinazione se non esiste
    install -d ${D}${sysconfdir}/wpa_supplicant
    
    # Installiamo il file con permessi 0600 (solo root può leggere)
    install -m 0600 ${WORKDIR}/wpa_supplicant-wlan0.conf ${D}${sysconfdir}/wpa_supplicant/wpa_supplicant-wlan0.conf
}