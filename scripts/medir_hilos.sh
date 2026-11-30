#!/usr/bin/env bash
# Rendimiento en lineas por segundo con 1, 2, 4 y 8 hilos parseadores.
# Uso: scripts/medir_hilos.sh [archivo.log] [repeticiones]
# Salida: resultados/hilos.csv (hilos,repeticion,lineas,segundos,lineas_por_segundo)
set -euo pipefail
cd "$(dirname "$0")/.."

LOG="${1:-logs/access_test.log}"
REPS="${2:-3}"
OUT=resultados/hilos.csv

mkdir -p resultados
echo "hilos,repeticion,lineas,segundos,lineas_por_segundo" > "$OUT"
echo "nucleos disponibles: $(nproc)"

for t in 1 2 4 8; do
    for r in $(seq 1 "$REPS"); do
        salida=$(./build/logpulse --texto -t "$t" "$LOG" 2>/dev/null)
        lineas=$(sed -n 's/.*Lineas leidas: \([0-9]*\).*/\1/p' <<< "$salida")
        seg=$(sed -n 's/.*Tiempo: \([0-9.]*\) s.*/\1/p' <<< "$salida")
        lps=$(awk -v l="$lineas" -v s="$seg" 'BEGIN { if (s > 0) printf "%.0f", l / s; else print 0 }')
        echo "$t,$r,$lineas,$seg,$lps" | tee -a "$OUT"
    done
done
echo "resultados en $OUT"
