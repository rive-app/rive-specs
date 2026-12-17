#!/bin/bash
# Regenerates the client bindings from the vendored protocol XMLs. The output
# is committed so the build needs no wayland-scanner.
set -e
cd "$(dirname "$0")"
for xml in *.xml; do
    name="${xml%.xml}"
    wayland-scanner client-header "$xml" "$name-client-protocol.h"
    wayland-scanner private-code "$xml" "$name-protocol.c"
done
