#version 460
#extension GL_GOOGLE_include_directive : require
#include "tra_world.glsl"

layout(vertices = 3) out;
in gl_PerVertex { vec4 gl_Position; } gl_in[];
out gl_PerVertex { vec4 gl_Position; } gl_out[];

#define DECLARE(i) layout(location = i) in vec4 inputData##i[]; layout(location = i) out vec4 outputData##i[];
WORLD_VARYINGS(DECLARE)
#undef DECLARE
layout(location = 11) in float inputFog[];
layout(location = 11) out float outputFog[];
layout(location = 12) patch out vec4 clipDisplacement;

void main() {
    gl_out[gl_InvocationID].gl_Position = gl_in[gl_InvocationID].gl_Position;
    #define COPY(i) outputData##i[gl_InvocationID] = inputData##i[gl_InvocationID];
    WORLD_VARYINGS(COPY)
    #undef COPY
    outputFog[gl_InvocationID] = inputFog[gl_InvocationID];

    if (gl_InvocationID == 0) {
        gl_TessLevelOuter[0] = world.settings.x;
        gl_TessLevelOuter[1] = world.settings.x;
        gl_TessLevelOuter[2] = world.settings.x;
        gl_TessLevelInner[0] = world.settings.x;
        clipDisplacement = vec4(0.0);

        if (world.settings.y > 0.0) {
            vec4 a = world.clipToObject * gl_in[0].gl_Position;
            vec4 b = world.clipToObject * gl_in[1].gl_Position;
            vec4 c = world.clipToObject * gl_in[2].gl_Position;
            if (min(min(abs(a.w), abs(b.w)), abs(c.w)) > 0.0001) {
                vec3 ab = b.xyz / b.w - a.xyz / a.w;
                vec3 ac = c.xyz / c.w - a.xyz / a.w;
                vec3 bc = c.xyz / c.w - b.xyz / b.w;
                vec3 normal = cross(ab, ac);
                float area = length(normal);
                if (area > 0.0001) {
                    float shortest = min(min(length(ab), length(ac)), length(bc));
                    float height = min(shortest * 0.08, world.settings.w) * world.settings.y;
                    clipDisplacement = world.objectToClip * vec4(normal * (height / area), 0.0);
                }
            }
        }
    }
}
