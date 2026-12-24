struct Fragment {
    float4 position : SV_Position;
    float2 uv : TEXCOORD0;
    float4 color : COLOR0;
    float4 clip : TEXCOORD1;
    float2 pointUV : TEXCOORD2;
};

Fragment vs(float2 p : POSITION, float2 uv : TEXCOORD0, float4 color : COLOR0, float4 clip : TEXCOORD1) {
    Fragment output;
    output.position = float4(2 * p.x - 1, 1 - 2 * p.y, 0, 1);
    output.uv = uv;
    output.color = color;
    output.clip = clip;
    output.pointUV = p;
    return output;
}

Texture2D<float4> atlas : register(t0);

float4 ps(Fragment f) : SV_Target {
    if (any(f.pointUV < f.clip.xy) || any(f.pointUV >= f.clip.zw)) discard;
    uint w, h;
    atlas.GetDimensions(w, h);
    int2 texel = clamp(int2(f.uv * float2(w,h)), 0, int2(w,h) - 1);
    return f.color * atlas.Load(int3(texel, 0));
}
