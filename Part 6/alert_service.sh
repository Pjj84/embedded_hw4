#!/usr/bin/env bash

# Configurable polling interval in seconds (defaults to 5 seconds if not set)
INTERVAL="${INTERVAL:-5}"
MASTER_PORT="${MASTER_PORT:-8080}"

SENSORS=(
    "101:temperature"
    "102:humidity"
    "103:motion"
    "104:temperature"
    "201:temperature"
    "202:humidity"
    "203:motion"
    "204:co2"
    "301:temperature"
    "302:humidity"
    "303:motion"
    "304:smoke"
)

# Optional: Handle Ctrl+C (SIGINT) cleanly
trap 'echo -e "\nStopping sensor polling."; exit 0' INT

echo "Starting sensor polling every ${INTERVAL} seconds... Press Ctrl+C to stop."

while true; do
    echo "=== Fetching Sensor Readings: $(date) ==="
    
    for entry in "${SENSORS[@]}"; do
        id="${entry%%:*}"
        type="${entry#*:}"
        
        URL="http://localhost:${MASTER_PORT}?sensor_id=${id}&sensor_type=${type}"
        
        echo "Requesting: $URL"
        curl -s "$URL" || echo " [Warning: Request to sensor_id $id failed]"
        echo ""
    done

    sleep "$INTERVAL"
done