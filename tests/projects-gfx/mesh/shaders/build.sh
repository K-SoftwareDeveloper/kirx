#!/bin/sh
set -eu
cd "$(dirname "$0")"
for shader in mesh.vert mesh.frag mesh.comp; do
    glslc "$shader" -o "$shader.spv"
done
