#!/bin/bash
# Copyright 2026 KU Leuven.
# Licensed under the Apache License, Version 2.0, see LICENSE for details.
# SPDX-License-Identifier: Apache-2.0
#
# SnaxGroupRule against the shared group cases (README.md), g++ only:
#   run.sh [OBJ_DIR]
# Builds tb.cpp, when stale (../build_tb.sh), with snax/snax_group.hpp into
# OBJ_DIR (default build/group), then runs it on every case in cases/ and in
# model_cases/ (the model's cases ahead of snax-forge's Chisel, README.md). Exit
# 1 on a difference.
set -e

here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../../.." && pwd)
obj=${1:-$root/build/group}

mkdir -p "$obj"
"$here/../build_tb.sh" "$0" "$obj/tb" "$here/tb.cpp" -I"$root/snax"
"$obj/tb" "$here"/cases/*.txt "$here"/model_cases/*.txt
