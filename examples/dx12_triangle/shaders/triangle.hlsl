float4 vs(uint i : SV_VertexID) : SV_Position {
    float2 p[3] = {float2(0, .8), float2(.7, -.7), float2(-.7, -.7)};
    return float4(p[i], 0, 1);
}

float4 ps(float4 p : SV_Position) : SV_Target {
    return float4(p.x / 800, p.y / 600, .9, 1);
}
