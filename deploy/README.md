<!-- SPDX-License-Identifier: AGPL-3.0-only -->
# Shooter MMO ClusterOps Production Deployment

This bundle runs a headless 4-cell (2x2) MMO shard cluster with a `BaseAppRouter`
gateway (`sh_router`), four `CellAppNode` processes (`sh_cell_nw`, `sh_cell_ne`,
`sh_cell_sw`, `sh_cell_se`), and a Caddy v2 TLS/WSS reverse proxy (`caddy`).

## Files

- `Dockerfile` - multi-stage Ubuntu 24.04 (`gcc-14`/`g++-14`, `cmake`, `ninja`)
  headless build producing lean `sh_router`, `sh_cell_node`, and `sh_server`
  binaries.
- `docker-compose.yml` - complete cluster topology, ports, volumes, and proxy.
- `Caddyfile` - automatic HTTPS/TLS termination for `wss://<domain>/ws` and
  the live ClusterOps dashboard under `/ops/`.

## Start the Cluster

From the repository root:

```bash
# Optional: set a public domain so Caddy provisions a real TLS certificate.
# DOMAIN=game.example.com docker compose -f deploy/docker-compose.yml up --build
DOMAIN=game.example.com docker compose -f deploy/docker-compose.yml up --build
```

If `DOMAIN` is omitted, Caddy defaults to `localhost` with its local CA.
Plain HTTP dashboard access is also published directly on port `8088`.

## Exposed Ports

| Port | Protocol | Service |
| --- | --- | --- |
| `27015` | UDP | `sh_router` native client gateway |
| `27050` | UDP | `sh_router` CellApp cluster bus |
| `27016` | TCP | `sh_router` raw binary WebSocket bridge |
| `8088` | TCP | `sh_router` ClusterOps dashboard HTTP server |
| `80` / `443` | TCP / UDP | `caddy` automatic TLS (`wss://` + HTTPS) |

## Connect Native UDP Clients

Point native clients at the router UDP gateway (`<host>:27015`), for example:

```bash
./build/sh_sandbox --connect <host>:27015
```

## Connect GitHub Pages WASM Clients

HTTPS-hosted WebAssembly clients must connect over secure `wss://` to avoid
browser mixed-content blocking. Append the WebSocket endpoint query parameter:

```text
https://<user>.github.io/<repo>/?connect=wss://game.example.com/ws
```

The `?ws=wss://game.example.com/ws` shorthand is also documented as a direct
WebSocket target for clients supporting that alias.

Caddy terminates TLS on port `443` and proxies `/ws` to `sh_router:27016`.

## Open the Live ClusterOps Dashboard

Direct local access:

```text
http://<host>:8088/
```

Proxied via Caddy:

```text
https://game.example.com/ops/
```

The dashboard polls `/api/state` every 500 ms and displays live KPI counters,
the 2D `(X, Z)` cell partition map with average tick-time heat coloring and
dynamic boundary shift highlights, and a per-cell status table.

## Stop the Cluster

```bash
docker compose -f deploy/docker-compose.yml down
```
