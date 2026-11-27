#version 460
#extension GL_GOOGLE_include_directive : require
#include "tra_world.glsl"

layout(triangles, equal_spacing, cw) in;
in gl_PerVertex { vec4 gl_Position; } gl_in[];
out gl_PerVertex { vec4 gl_Position; };
invariant gl_Position;

#define DECLARE(i) layout(location = i) in vec4 inputData##i[]; layout(location = i) out vec4 outputData##i;
WORLD_VARYINGS(DECLARE)
#undef DECLARE
layout(location = 11) in float inputFog[];
layout(location = 11) out float outputFog;
layout(location = 12) patch in vec4 clipDisplacement;

#define INTERPOLATE(a) (a[0] * gl_TessCoord.x + a[1] * gl_TessCoord.y + a[2] * gl_TessCoord.z)

void main() {
    #define COPY(i) outputData##i = INTERPOLATE(inputData##i);
    WORLD_VARYINGS(COPY)
    #undef COPY
    outputFog = INTERPOLATE(inputFog);

    vec4 referencePosition = gl_in[0].gl_Position * gl_TessCoord.x
                           + gl_in[1].gl_Position * gl_TessCoord.y
                           + gl_in[2].gl_Position * gl_TessCoord.z;
    // The geometric offset and its slope go to zero at all original edges,
    // including boundaries with unmodified materials and disconnected meshes.
    float shape = 27.0 * gl_TessCoord.x * gl_TessCoord.y * gl_TessCoord.z;
    vec2 uv = outputData1.xy;
    float detail = sin(dot(uv, vec2(18.0, 13.0))) * sin(dot(uv, vec2(-11.0, 19.0)));
    vec4 offset = clipDisplacement * (shape * shape * (0.65 + 0.35 * detail));
    gl_Position = referencePosition + offset;

    if (world.settings.z > 0.5 && min(abs(gl_Position.w), abs(referencePosition.w)) > 0.0001) {
        float depthDelta = gl_Position.z / gl_Position.w - referencePosition.z / referencePosition.w;
        outputData3.x = clamp(outputData3.x + depthDelta * world.exportScale.y, 0.0, 1.0);
    } else {
        outputFog += offset.z * world.exportScale.x;
    }
}
