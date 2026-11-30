#!/bin/bash
set -euo pipefail

exec xvfb-run -a -s '-screen 0 1024x768x24' "$(dirname "${BASH_SOURCE[0]}")/run-tests.sh" qt_test
