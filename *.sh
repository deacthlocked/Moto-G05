#!/system/bin/sh
set -eu

IFACE="${IFACE:-wlan0}"
VOICE_PORT="${VOICE_PORT:-45000}"
TABLE_ID="${TABLE_ID:-120}"

if [ "$(id -u)" -ne 0 ]; then
  echo "Se requiere root (su -c $0 ...)" >&2
  exit 1
fisudo asterisk -rx "core reload"
sudo asterisk -rx "pjsip show endpoints"
fi

GW="$(ip -4 route show dev "$IFACE" | awk '/default/ {print $3; exit}')"
SUBNET="$(ip -4 route show dev "$IFACE" | awk '/proto kernel/ {print $1; exit}')"

ip route flush table "$TABLE_ID" 2>/dev/null || true
[ -n "$SUBNET" ] && ip route replace "$SUBNET" dev "$IFACE" table "$TABLE_ID"
[ -n "$GW" ] && ip route replace default via "$GW" dev "$IFACE" table "$TABLE_ID"

ip rule del dport "$VOICE_PORT" lookup "$TABLE_ID" 2>/dev/null || true
ip rule del sport "$VOICE_PORT" lookup "$TABLE_ID" 2>/dev/null || true
ip rule add dport "$VOICE_PORT" lookup "$TABLE_ID" priority 9000
ip rule add sport "$VOICE_PORT" lookup "$TABLE_ID" priority 9001

# Marca DSCP EF (46) para prioridad de voz en APs Wi-Fi con WMM
iptables -t mangle -D OUTPUT -p udp --dport "$VOICE_PORT" -j DSCP --set-dscp 46 2>/dev/null || true
iptables -t mangle -A OUTPUT -p udp --dport "$VOICE_PORT" -j DSCP --set-dscp 46

echo "Ruta Wi-Fi ($IFACE) y QoS DSCP EF activos en UDP/$VOICE_PORT"
if [ "$#" -gt 0 ]; then
  exec nice -n -10 "$@"
fi
su -c "dumpsys deviceidle whitelist +com.kali.wifivoice
