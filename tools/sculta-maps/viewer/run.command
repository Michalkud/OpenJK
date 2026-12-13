#!/bin/sh
cd "$(dirname "$0")" || exit 1
(sleep 1; open http://localhost:8417/) &
exec python3 -m http.server 8417 --bind 127.0.0.1
