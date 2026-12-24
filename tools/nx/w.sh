#!/bin/bash
# Run a command in the synced WSL checkout with the build environment set: tools/nx/w.sh make -j build
set -euo pipefail
"$(dirname "$0")/sync.sh"
cd "$HOME/$(basename "$(cd "$(dirname "$0")/../.." && pwd)")"
source tools/nx/env.sh
exec "$@"
