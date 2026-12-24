#!/bin/sh
set -eu
cd "$(dirname "$0")"
for stage in vs ps; do
    dxc -T "${stage}_6_0" -E "$stage" -Fo "triangle.$stage.dxil" triangle.hlsl
done
