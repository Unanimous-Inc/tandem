#!/usr/bin/env bash
# The PostgreSQL driver against a real server, in a container this script starts
# and stops.
#
#   ./tests/live/pg.sh
#
# Not part of `make test`: it needs Docker and a Postgres image, which the CI
# matrix does not provide to the case suite. It is the proof that carries the
# driver's claim, so it is a script a reader can run rather than a case that
# would skip itself on a machine without Docker.
#
# The server is postgres:16 with its default
# `scram-sha-256` authentication, which is what a current server uses.
set -euo pipefail

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$(dirname "$here")")
tandem=$root/bin/tandem
port=${PG_LIVE_PORT:-55432}
name=db-pg-live

if ! command -v docker >/dev/null 2>&1; then
    echo "pg live: docker is not installed" >&2
    exit 2
fi
if [ ! -x "$tandem" ]; then
    echo "pg live: build the compiler first (make)" >&2
    exit 2
fi

cleanup() {
    docker rm -f "$name" >/dev/null 2>&1 || true
}
trap cleanup EXIT

docker rm -f "$name" >/dev/null 2>&1 || true
docker run -d --name "$name" \
    -e POSTGRES_PASSWORD=secret -e POSTGRES_USER=tandem -e POSTGRES_DB=tandem \
    -p "$port:5432" postgres:16 >/dev/null

echo "pg live: waiting for $name on 127.0.0.1:$port"
# TCP, not the socket: during initdb the entrypoint starts a temporary server
# on the socket alone, and pg_isready answers it before the real one is up.
for _ in $(seq 1 60); do
    if docker exec "$name" pg_isready -h 127.0.0.1 -p 5432 -U tandem -d tandem >/dev/null 2>&1; then break; fi
    sleep 1
done
if ! docker exec "$name" pg_isready -h 127.0.0.1 -p 5432 -U tandem -d tandem >/dev/null 2>&1; then
    echo "pg live: the server never came up" >&2
    docker logs "$name" >&2 || true
    exit 1
fi

work=$(mktemp -d)
PG_HOST=127.0.0.1 PG_PORT=$port PG_USER=tandem PG_PASSWORD=secret PG_DB=tandem \
    "$tandem" build -o "$work/pg-live" "$here/pg.tdm"

echo "pg live: the driver, the protocol, COPY, LISTEN/NOTIFY and the pool"
PG_STAGE=main PG_HOST=127.0.0.1 PG_PORT=$port PG_USER=tandem PG_PASSWORD=secret PG_DB=tandem \
    timeout 300 "$work/pg-live"

echo "pg live: the server killed mid-query"
PG_STAGE=kill PG_HOST=127.0.0.1 PG_PORT=$port PG_USER=tandem PG_PASSWORD=secret PG_DB=tandem \
    "$work/pg-live" &
victim=$!
sleep 1
docker kill "$name" >/dev/null 2>&1 || true
wait "$victim"

echo "pg live: ok"
