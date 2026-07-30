#!/bin/bash

# Function containing the sensor trigger logic
trigger_sensors() {
    echo "=== Triggering Sensor Endpoints ==="

    # 1. Load MASTER_PORT from .env file
    ENV_FILE=".env"
    if [ -f "$ENV_FILE" ]; then
        # Extract MASTER_PORT ignoring comments and quotes
        MASTER_PORT=$(grep -E '^MASTER_PORT=' "$ENV_FILE" | cut -d '=' -f2 | tr -d '"' | tr -d "'")
    fi

    # Fallback or exit if MASTER_PORT isn't found
    if [ -z "$MASTER_PORT" ]; then
        echo "Warning: MASTER_PORT not found in $ENV_FILE. Defaulting to port 8000."
        MASTER_PORT=8000
    fi

    echo "Using MASTER_PORT: $MASTER_PORT"

    # 2. Define sensor ID and type pairs (id:type)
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

    # 3. Loop over pairs and send curl requests
    for entry in "${SENSORS[@]}"; do
        id="${entry%%:*}"
        type="${entry#*:}"
        
        # URL template matching your spec: ?sensor_id{id}=&sensor_type={type}
        URL="http://localhost:${MASTER_PORT}?sensor_id=${id}&sensor_type=${type}"
        
        echo "Requesting: $URL"
        curl -s "$URL" || echo " [Warning: Request to sensor_id $id failed]"
        echo ""
    done

    echo "=== All Sensor Requests Sent ==="
}

# Execute the block twice with a 5-second pause between runs
for run in {1..2}; do
    echo "----------------------------------------"
    echo "Starting Execution Run #$run"
    echo "----------------------------------------"
    
    trigger_sensors
    
    # Add a short delay between execution runs (skipped on the last run)
    if [ "$run" -lt 2 ]; then
        echo -e "\nWaiting 5 seconds before starting the next run...\n"
        sleep 5
    fi
done
