#!/usr/bin/env bash
# The MongoDB driver against a real server, in a container this script starts
# and stops.
#
#   ./tests/live/mongo.sh
#
# Not part of `make test`: it needs Docker and a mongo image, which the case
# suite does not provide. The container joins the host network because Docker
# bridge port publishing on this build host assigns no reachable address.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$(dirname "$here")")
tandem=$root/bin/tandem
port=${MONGO_LIVE_PORT:-47017}
name=db-mongo-live
auth_name=db-mongo-auth
auth_port=$((port + 1))

if ! command -v docker >/dev/null 2>&1; then
    echo "mongo live: docker is not installed" >&2
    exit 2
fi
if [ ! -x "$tandem" ]; then
    echo "mongo live: build the compiler first (make)" >&2
    exit 2
fi

cleanup() {
    docker rm -f "$name" >/dev/null 2>&1 || true
    docker rm -f "$auth_name" >/dev/null 2>&1 || true
}
trap cleanup EXIT

docker rm -f "$name" >/dev/null 2>&1 || true
docker run -d --name "$name" --network host mongo:7 \
    --bind_ip 127.0.0.1 --port "$port" --quiet >/dev/null

echo "mongo live: waiting for $name on 127.0.0.1:$port"
up=0
for _ in $(seq 1 60); do
    if docker exec "$name" mongosh --quiet --port "$port" --eval \
        'quit(db.runCommand({ping:1}).ok ? 0 : 1)' >/dev/null 2>&1; then
        up=1
        break
    fi
    sleep 1
done
if [ "$up" != 1 ]; then
    echo "mongo live: the server never came up" >&2
    docker logs "$name" >&2 || true
    exit 1
fi

work=$(mktemp -d)
"$tandem" build -o "$work/mongo-live" "$here/mongo.tdm"

echo "mongo live: BSON over OP_MSG, CRUD, cursors, aggregate and refusals"
MONGO_HOST=127.0.0.1 MONGO_PORT=$port MONGO_DB=tdm_live \
    timeout 300 "$work/mongo-live"

echo "mongo live: SCRAM-SHA-256 against a server started with --auth"
docker run -d --name "$auth_name" --network host mongo:7 \
    --bind_ip 127.0.0.1 --port "$auth_port" --auth --quiet >/dev/null
up=0
for _ in $(seq 1 60); do
    if docker exec "$auth_name" mongosh --quiet --port "$auth_port" --eval \
        'quit(db.runCommand({ping:1}).ok ? 0 : 1)' >/dev/null 2>&1; then
        up=1
        break
    fi
    sleep 1
done
if [ "$up" != 1 ]; then
    echo "mongo live: the auth server never came up" >&2
    docker logs "$auth_name" >&2 || true
    exit 1
fi
"$tandem" build -o "$work/mongo-auth" "$here/mongo_auth.tdm"
MONGO_HOST=127.0.0.1 MONGO_PORT=$auth_port MONGO_DB=tdm_auth \
    timeout 300 "$work/mongo-auth"

echo "mongo live: ok"
