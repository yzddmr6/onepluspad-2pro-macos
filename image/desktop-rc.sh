#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause-Patent
set -eu
exec /bin/sh /opt/erhai/libexec/erhai-state.sh --watch --start-gpu </dev/null >/dev/console 2>&1
