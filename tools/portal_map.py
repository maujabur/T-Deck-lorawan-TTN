#!/usr/bin/env python3
"""
portal_map.py - mapa de cobertura LoRaWAN a partir dos eventos do Portal MoT.

Entrada: arquivo de texto com os eventos copiados da tela "Dados em tempo
real" do portal (o texto pode ter as linhas de data/tipo entre os JSONs;
o script pega só os objetos JSON do tipo "uplink").

Decodifica o payload v1 do T-Deck (firmware t-deck-algar, porta 2):
  [0] flags (bit0 = GPS atual, bits 4-7 = versão) | [1..4] lat*1e6 int32 |
  [5..8] lon*1e6 int32 | [9..10] bateria mV | [11] satélites

Saídas (ao lado do arquivo de entrada, mesmo nome):
  <nome>.csv   um ponto por uplink com GPS (melhor gateway, nº de gateways)
  <nome>.html  mapa (Leaflet/OpenStreetMap) com pontos coloridos pelo melhor
               SNR e os gateways que ouviram cada ponto

Uso:
  python3 tools/portal_map.py tmp/portal_2026-12-02.txt
  python3 tools/portal_map.py tmp/dados.txt --device 8189e056cf2fd5be

Só usa a biblioteca padrão do Python. O HTML carrega o Leaflet de um CDN,
então abrir o mapa precisa de internet.
"""
import argparse
import base64
import csv
import html
import json
import os
import struct
import sys
from datetime import datetime, timedelta, timezone

TZ = timezone(timedelta(hours=-3))   # horário de Brasília (só para exibir)
MAP_PORT = 2


def extract_json_objects(text):
    """Acha todos os objetos JSON de topo no texto, ignorando o que há entre eles."""
    dec = json.JSONDecoder()
    i, n = 0, len(text)
    while i < n:
        j = text.find("{", i)
        if j < 0:
            break
        try:
            obj, end = dec.raw_decode(text, j)
        except json.JSONDecodeError:
            i = j + 1
            continue
        if isinstance(obj, dict):
            yield obj
        i = end


def decode_payload_v1(b64):
    """Retorna dict com a posição, ou None se o payload não for o v1 do mapa."""
    try:
        d = base64.b64decode(b64)
    except (ValueError, TypeError):
        return None
    if len(d) != 12 or (d[0] >> 4) != 1:
        return None
    lat, lon = struct.unpack(">ii", d[1:9])
    return {
        "gps": bool(d[0] & 0x01),
        "lat": lat / 1e6,
        "lon": lon / 1e6,
        "bat_mv": struct.unpack(">H", d[9:11])[0],
        "sats": d[11],
    }


def snr_color(snr):
    # Limiares pensando em SF12 (demodula até ~-20 dB) e nos nós fixos que
    # vão usar SF mais rápido: verde sobra margem, vermelho no limite.
    if snr >= 0:
        return "#1a9850"   # verde
    if snr >= -7:
        return "#a6d96a"   # verde claro
    if snr >= -15:
        return "#fdae61"   # laranja
    return "#d73027"       # vermelho


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("entrada", help="arquivo .txt com os eventos copiados do portal")
    ap.add_argument("--device", help="DevEUI a filtrar (padrão: todos)")
    args = ap.parse_args()

    with open(args.entrada, encoding="utf-8") as f:
        text = f.read()

    seen = set()
    points, gateways = [], {}
    stats = {"uplinks": 0, "sem_gps": 0, "outro_payload": 0}
    counters = {}   # device -> set(counter_up)

    for ev in extract_json_objects(text):
        if ev.get("type") != "uplink":
            continue
        meta, params = ev.get("meta", {}), ev.get("params", {})
        dev = meta.get("device", "?")
        if args.device and dev.lower() != args.device.lower():
            continue
        h = meta.get("packet_hash")
        if h in seen:
            continue                       # o mesmo evento colado duas vezes
        seen.add(h)
        stats["uplinks"] += 1
        counters.setdefault(dev, set()).add(params.get("counter_up"))

        if params.get("port") != MAP_PORT:
            stats["outro_payload"] += 1
            continue
        p = decode_payload_v1(params.get("payload", ""))
        if p is None:
            stats["outro_payload"] += 1
            continue
        if not p["gps"]:
            stats["sem_gps"] += 1
            continue

        gws = params.get("gateways", [])
        for g in gws:
            gateways[g["gateway"]] = (g.get("lat"), g.get("lng"))
        # Melhor gateway: maior SNR; no empate, maior RSSI.
        best = max(gws, key=lambda g: (g.get("snr", -99), g.get("rssi", -999))) if gws else {}
        t = datetime.fromtimestamp(params.get("rx_time", meta.get("time", 0)), TZ)
        mod = params.get("radio", {}).get("modulation", {})
        points.append({
            "hora": t.strftime("%Y-%m-%d %H:%M:%S"),
            "device": dev,
            "counter_up": params.get("counter_up"),
            "lat": p["lat"], "lon": p["lon"], "sats": p["sats"], "bat_mv": p["bat_mv"],
            "sf": mod.get("spreading"),
            "n_gateways": len(gws),
            "melhor_gw": best.get("gateway", ""),
            "melhor_snr": best.get("snr"),
            "melhor_rssi": best.get("rssi"),
            "gws": [(g["gateway"], g.get("rssi"), g.get("snr")) for g in gws],
        })

    points.sort(key=lambda r: (r["device"], r["counter_up"]))
    base = os.path.splitext(args.entrada)[0]

    # ---- CSV ----
    cols = ["hora", "device", "counter_up", "lat", "lon", "sats", "bat_mv", "sf",
            "n_gateways", "melhor_gw", "melhor_snr", "melhor_rssi"]
    with open(base + ".csv", "w", newline="", encoding="utf-8") as f:
        w = csv.DictWriter(f, fieldnames=cols, extrasaction="ignore")
        w.writeheader()
        w.writerows(points)

    # ---- Lacunas no contador (uplinks enviados e não recebidos) ----
    gaps = {}
    for dev, cs in counters.items():
        cs = sorted(c for c in cs if c is not None)
        if cs:
            missing = sorted(set(range(cs[0], cs[-1] + 1)) - set(cs))
            if missing:
                gaps[dev] = missing

    # ---- HTML ----
    js_points = [{
        "lat": r["lat"], "lon": r["lon"], "color": snr_color(r["melhor_snr"]),
        "popup": (f"<b>{html.escape(r['hora'])}</b><br>uplink #{r['counter_up']} "
                  f"SF{r['sf']}<br>{r['n_gateways']} gateway(s), melhor SNR "
                  f"{r['melhor_snr']} dB / RSSI {r['melhor_rssi']} dBm<br>"
                  + "<br>".join(f"{html.escape(g)}: {rs} dBm, {sn} dB"
                                for g, rs, sn in sorted(r["gws"], key=lambda x: -(x[2] or -99)))),
    } for r in points]
    js_gws = [{"id": g, "lat": la, "lon": lo} for g, (la, lo) in gateways.items()
              if la is not None and lo is not None]
    page = f"""<!doctype html>
<html><head><meta charset="utf-8"><title>Cobertura LoRaWAN - {html.escape(os.path.basename(base))}</title>
<link rel="stylesheet" href="https://unpkg.com/leaflet@1.9.4/dist/leaflet.css">
<script src="https://unpkg.com/leaflet@1.9.4/dist/leaflet.js"></script>
<style>html,body,#map{{height:100%;margin:0}}
.leg{{background:#fff;padding:6px 8px;font:12px sans-serif;line-height:18px}}
.leg i{{display:inline-block;width:12px;height:12px;border-radius:6px;margin-right:6px}}</style>
</head><body><div id="map"></div><script>
const pts = {json.dumps(js_points)};
const gws = {json.dumps(js_gws)};
const map = L.map('map');
L.tileLayer('https://{{s}}.tile.openstreetmap.org/{{z}}/{{x}}/{{y}}.png',
  {{maxZoom: 19, attribution: '&copy; OpenStreetMap'}}).addTo(map);
const all = [];
gws.forEach(g => {{
  L.marker([g.lat, g.lon], {{opacity: 0.6}}).bindPopup('gateway ' + g.id).addTo(map);
  all.push([g.lat, g.lon]);
}});
pts.forEach(p => {{
  L.circleMarker([p.lat, p.lon], {{radius: 7, color: '#333', weight: 1,
    fillColor: p.color, fillOpacity: 0.9}}).bindPopup(p.popup).addTo(map);
  all.push([p.lat, p.lon]);
}});
if (all.length) map.fitBounds(all, {{padding: [30, 30]}}); else map.setView([-23.55, -46.63], 12);
const leg = L.control({{position: 'bottomright'}});
leg.onAdd = () => {{ const d = L.DomUtil.create('div', 'leg'); d.innerHTML =
  '<b>Melhor SNR</b><br><i style="background:#1a9850"></i>&ge; 0 dB<br>' +
  '<i style="background:#a6d96a"></i>-7 a 0<br><i style="background:#fdae61"></i>-15 a -7<br>' +
  '<i style="background:#d73027"></i>&lt; -15<br>{len(points)} pontos, {len(js_gws)} gateways'; return d; }};
leg.addTo(map);
</script></body></html>
"""
    with open(base + ".html", "w", encoding="utf-8") as f:
        f.write(page)

    print(f"Uplinks lidos: {stats['uplinks']} | com GPS (no mapa): {len(points)} | "
          f"sem GPS: {stats['sem_gps']} | outro payload/porta: {stats['outro_payload']}")
    print(f"Gateways distintos: {len(js_gws)}")
    for dev, miss in gaps.items():
        print(f"Lacunas no contador de {dev} (enviados e não recebidos, ou não copiados): {miss}")
    print(f"Gerado: {base}.csv")
    print(f"Gerado: {base}.html")
    return 0


if __name__ == "__main__":
    sys.exit(main())
