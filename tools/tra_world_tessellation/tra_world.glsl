// DXVK's two verified Shader Model 1 world vertex shaders use locations 0–10
// for vector varyings and location 11 for fog.
#define WORLD_VARYINGS(M) M(0) M(1) M(2) M(3) M(4) M(5) M(6) M(7) M(8) M(9) M(10)

layout(std140, set = 1, binding = 7) uniform WorldDraw {
    mat4 objectToClip;
    mat4 clipToObject;
    vec4 settings; // edge level, relief fraction, depth shader flag, maximum height
    vec4 exportScale; // fog scale, depth export scale
} world;
