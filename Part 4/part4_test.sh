#!/bin/bash

# Exit immediately if a command exits with a non-zero status
set -e

# Detect if sudo is installed and set the variable accordingly
if command -v sudo &> /dev/null; then
    SUDO="sudo"
else
    SUDO=""
fi

echo "=== Checking for curl, Docker, and Docker Compose ==="

# 1. Check and Install curl
if ! command -v curl &> /dev/null; then
    echo "curl is not installed."
    read -p "Would you like to install curl? (y/n): " -n 1 -r
    echo
    if [[ $REPLY =~ ^[Yy]$ ]]; then
        echo "Installing curl..."
        $SUDO apt-get update
        $SUDO apt-get install -y curl
        echo "curl installed successfully."
    else
        echo "curl installation skipped. Note: Docker or Docker Compose installation may fail without curl."
    fi
else
    echo "curl is already installed."
fi

# 2. Check and Install Docker
if ! command -v docker &> /dev/null; then
    echo "Docker is not installed."
    read -p "Would you like to install Docker? (y/n): " -n 1 -r
    echo
    if [[ $REPLY =~ ^[Yy]$ ]]; then
        echo "Installing Docker..."
        
        $SUDO apt-get update
        $SUDO apt-get install -y \
            ca-certificates \
            curl \
            gnupg \
            lsb-release

        $SUDO mkdir -p /etc/apt/keyrings
        curl -fsSL https://download.docker.com/linux/ubuntu/gpg | $SUDO gpg --dearmor -o /etc/apt/keyrings/docker.gpg

        echo \
          "deb [arch=$(dpkg --print-architecture) signed-by=/etc/apt/keyrings/docker.gpg] https://download.docker.com/linux/ubuntu \
          $(lsb_release -cs) stable" | $SUDO tee /etc/apt/sources.list.d/docker.list > /dev/null

        $SUDO apt-get update
        $SUDO apt-get install -y docker-ce docker-ce-cli containerd.io docker-buildx-plugin docker-compose-plugin
        
        echo "Docker installed successfully."
    fi
else
    echo "Docker is already installed."
fi

# Fix / Prevent overlay2 storage driver issues (Container/WSL environments)
echo "=== Configuring Docker Storage Driver & Daemon Settings ==="
$SUDO mkdir -p /etc/docker

if ! modprobe overlay &> /dev/null && [ ! -f /etc/docker/daemon.json ]; then
    echo "Overlay kernel module unavailable. Configuring Docker daemon to use 'vfs' storage driver..."
    cat <<EOF | $SUDO tee /etc/docker/daemon.json > /dev/null
{
  "storage-driver": "vfs"
}
EOF
fi

# 3. Check and Start Docker Service safely
if command -v docker &> /dev/null; then
    if [ -d /run/systemd/system ] && command -v systemctl &> /dev/null; then
        echo "Checking Docker service status..."
        $SUDO systemctl restart docker || true
        $SUDO systemctl enable docker || true
    else
        echo "Systemd is not active. Attempting manual dockerd startup check..."
        if ! docker info &> /dev/null; then
            echo "Starting Docker daemon in background..."
            $SUDO service docker start &> /dev/null || $SUDO dockerd &> /tmp/dockerd.log &
            sleep 3
        fi
    fi
fi

# 4. Check and Install Docker Compose
if ! docker compose version &> /dev/null && ! command -v docker-compose &> /dev/null; then
    echo "Docker Compose is not installed."
    read -p "Would you like to install Docker Compose? (y/n): " -n 1 -r
    echo
    if [[ $REPLY =~ ^[Yy]$ ]]; then
        echo "Installing Docker Compose..."
        COMPOSE_VERSION=$(curl -s https://api.github.com/repos/docker/compose/releases/latest | grep '"tag_name":' | sed -E 's/.*"([^"]+)".*/\1/')
        $SUDO curl -L "https://github.com/docker/compose/releases/download/${COMPOSE_VERSION}/docker-compose-$(uname -s)-$(uname -m)" -o /usr/local/bin/docker-compose
        $SUDO chmod +x /usr/local/bin/docker-compose
        echo "Docker Compose installed successfully."
    fi
else
    echo "Docker Compose is already installed."
fi

# 5. Configure Docker permissions
if command -v docker &> /dev/null; then
    if ! groups $USER | grep -q '\bdocker\b'; then
        echo "Adding current user to the 'docker' group..."
        $SUDO usermod -aG docker $USER
    fi
fi

echo "=== Verification ==="
command -v curl &> /dev/null && curl --version | head -n 1
command -v docker &> /dev/null && docker --version
docker compose version &> /dev/null && docker compose version || docker-compose --version

echo "=== Building and Starting Containers ==="

DOCKER_CMD="docker compose"
if ! docker compose version &> /dev/null; then
    DOCKER_CMD="docker-compose"
fi

if docker info &> /dev/null; then
    $DOCKER_CMD build --build-arg CACHEBUST=1
    $DOCKER_CMD up -d
else
    echo "Executing with elevated permissions for current session..."
    $SUDO $DOCKER_CMD build --build-arg CACHEBUST=1
    $SUDO $DOCKER_CMD up -d
fi

echo "=== Triggering Sensor Endpoints ==="

ENV_FILE=".env"
if [ -f "$ENV_FILE" ]; then
    MASTER_PORT=$(grep -E '^MASTER_PORT=' "$ENV_FILE" | cut -d '=' -f2 | tr -d '"' | tr -d "'")
fi

if [ -z "$MASTER_PORT" ]; then
    echo "Warning: MASTER_PORT not found in $ENV_FILE. Defaulting to port 8000."
    MASTER_PORT=8000
fi

echo "Using MASTER_PORT: $MASTER_PORT"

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

# Brief delay to allow services to settle
echo "Waiting 3 seconds for services to settle..."
sleep 3

for entry in "${SENSORS[@]}"; do
    id="${entry%%:*}"
    type="${entry#*:}"
    
    echo "Name: "
    URL="http://localhost:${MASTER_PORT}?sensor_id=${id}&field_type=0"
    echo "Requesting: $URL"
    curl -s "$URL" || echo " [Warning: Request to sensor_id $id failed]"
    echo ""

    echo "Location: "
    URL="http://localhost:${MASTER_PORT}?sensor_id=${id}&field_type=1"
    echo "Requesting: $URL"
    curl -s "$URL" || echo " [Warning: Request to sensor_id $id failed]"
    echo ""

    echo "Last Value: "
    URL="http://localhost:${MASTER_PORT}?sensor_id=${id}&field_type=2"
    echo "Requesting: $URL"
    curl -s "$URL" || echo " [Warning: Request to sensor_id $id failed]"
    echo ""
    
done

echo "=== Stopping Docker Services ==="

if docker info &> /dev/null; then
    $DOCKER_CMD down
else
    $SUDO $DOCKER_CMD down
fi

echo "=== Script Execution Complete ==="