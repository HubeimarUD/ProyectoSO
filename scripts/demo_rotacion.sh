#!/usr/bin/env bash
# Demo del modo vivo con rotacion. En OTRA terminal, antes de lanzar esto:
#   ./build/logpulse -m vivo logs/vivo.log
# Este script escribe trafico con loggen, rota el archivo como lo haria logrotate (renombrar a .1 y
# abrir uno nuevo) y al final dice cuantas lineas escribio en total. Ese numero debe coincidir con
# "Lineas leidas" del panel al salir con q: ni perdidas ni duplicadas.
# Uso: scripts/demo_rotacion.sh [lineas_por_segundo] [segundos_por_tramo]
set -euo pipefail
cd "$(dirname "$0")/.."

RATE="${1:-2000}"
DUR="${2:-8}"
LOG=logs/vivo.log

mkdir -p logs
rm -f "$LOG" "$LOG.1"

echo "tramo 1: $RATE lineas/s durante $DUR s en $LOG"
./build/loggen -r "$RATE" -o "$LOG" &
pid=$!
sleep "$DUR"

echo "rotacion: $LOG -> $LOG.1 (loggen sigue escribiendo un momento en el archivo renombrado)"
mv "$LOG" "$LOG.1"
sleep 1
kill -INT "$pid"
wait "$pid" || true

echo "tramo 2: archivo nuevo $LOG"
./build/loggen -r "$RATE" -o "$LOG" &
pid=$!
sleep "$DUR"
kill -INT "$pid"
wait "$pid" || true

a=$(wc -l < "$LOG.1")
b=$(wc -l < "$LOG")
echo "escritas: $a en $LOG.1 + $b en $LOG = $((a + b)) lineas"
echo "ahora pulsa q en logpulse y compara con 'Lineas leidas'"
