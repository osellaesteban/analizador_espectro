#!/usr/bin/env python3
"""Escucha el aviso (broadcast UDP, puerto 48500) que manda el analizador espectral
cuando esta conectado a la red y nadie usa la app. Muestra la IP donde abrirlo.
Uso:  python tools/buscar_espectro.py
Funciona en la misma subred que el equipo (si hay 'aislamiento de clientes' en el AP, no llega).
"""
import socket, time

PORT = 48500
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("", PORT))
print(f"Escuchando avisos en UDP {PORT}... (Ctrl+C para salir)")
last = {}
while True:
    data, addr = s.recvfrom(512)
    txt = data.decode(errors="replace")
    if not txt.startswith("ESPECTRO;"):
        continue
    f = dict(kv.split("=", 1) for kv in txt.split(";")[1:] if "=" in kv)
    if time.time() - last.get(addr[0], 0) > 30:
        print(f"[{time.strftime('%H:%M:%S')}] Analizador en {f.get('url', addr[0])}  (red \"{f.get('ssid','?')}\", {f.get('host','')})")
    last[addr[0]] = time.time()
