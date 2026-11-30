#!/usr/bin/env bash
# Compara el lector read() contra mmap(): tiempo, fallos de pagina menores y mayores y memoria residente.
# Uso: scripts/comparar_mmap.sh [archivo.log] [repeticiones] [hilos]
# Salida: resultados/mmap.csv
# Para medir con cache fria hay que vaciar la cache de paginas antes de cada corrida (necesita root):
#   sync; echo 3 | sudo tee /proc/sys/vm/drop_caches
# El script lo intenta si se ejecuta con sudo; si no, mide con cache caliente y lo anota en la columna cache.
set -euo pipefail
cd "$(dirname "$0")/.."

LOG="${1:-logs/access_test.log}"
REPS="${2:-3}"
HILOS="${3:-4}"
OUT=resultados/mmap.csv

mkdir -p resultados
echo "lector,cache,repeticion,lineas,segundos,fallos_menores,fallos_mayores,rss_max_trabajador_kb" > "$OUT"

limpiar_cache() {
    if [ "$(id -u)" -eq 0 ]; then
        sync
        echo 3 > /proc/sys/vm/drop_caches
        echo fria
    else
        echo caliente
    fi
}

for lector in read mmap; do
    for r in $(seq 1 "$REPS"); do
        cache=$(limpiar_cache)
        salida=$(./build/logpulse --texto -l "$lector" -t "$HILOS" "$LOG" 2>/dev/null)
        lineas=$(sed -n 's/.*Lineas leidas: \([0-9]*\).*/\1/p' <<< "$salida")
        seg=$(sed -n 's/.*Tiempo: \([0-9.]*\) s.*/\1/p' <<< "$salida")
        menores=$(sed -n 's/.*fallos_menores=\([0-9]*\).*/\1/p' <<< "$salida")
        mayores=$(sed -n 's/.*fallos_mayores=\([0-9]*\).*/\1/p' <<< "$salida")
        rss=$(sed -n 's/.*rss_max_trabajador_kb=\([0-9]*\).*/\1/p' <<< "$salida")
        echo "$lector,$cache,$r,$lineas,$seg,$menores,$mayores,$rss" | tee -a "$OUT"
    done
done
echo "resultados en $OUT"
