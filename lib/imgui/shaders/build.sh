#!/bin/sh
set -eu
cd "$(dirname "$0")"
dx=../../../tests/projects-dx/mesh/shaders
vk=../../../tests/projects-gfx/mesh/shaders
for stage in vs ps; do
    dxc -T "${stage}_6_0" -E "$stage" -Fo "$dx/panel.$stage.dxil" panel.hlsl
done
dxc -spirv -T vs_6_0 -E vs -fspv-entrypoint-name=main -fvk-invert-y -Fo "$vk/panel.vert.spv" panel.hlsl
dxc -spirv -T ps_6_0 -E ps -fspv-entrypoint-name=main -fvk-t-shift 1 0 -Fo "$vk/panel.frag.spv" panel.hlsl
