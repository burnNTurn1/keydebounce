#!/bin/bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cmake --install "$root/build" --prefix /usr/local
systemctl daemon-reload
systemctl enable --now keydebounce.service
