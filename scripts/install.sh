#!/bin/bash
set -euo pipefail

root="$(cd "$(dirname "$0")/.." && pwd)"
cmake --install "$root/build" --prefix /usr/local
udevadm control --reload-rules
systemctl daemon-reload
systemctl enable keydebounce.service
systemctl restart keydebounce.service
