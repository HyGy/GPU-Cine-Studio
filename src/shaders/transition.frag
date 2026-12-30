#version 440
// The small pictures of the transition types (TransitionCard.qml): `to` comes in over `from`.
// `mask` is the wipe's own mask, 0..1 (scripts/make-transition-pictures.py): at progress p
// the new picture is where the mask is below p, as in smptealpha / gccwipe.
// Compiled to transition.frag.qsb by that script.
layout(location = 0) in vec2 qt_TexCoord0;
layout(location = 0) out vec4 fragColor;
layout(std140, binding = 0) uniform buf {
    mat4 qt_Matrix;
    float qt_Opacity;
    float progress;
    float dissolve;             // 1: no mask, the whole picture fades
};
layout(binding = 1) uniform sampler2D from;
layout(binding = 2) uniform sampler2D to;
layout(binding = 3) uniform sampler2D mask;

void main()
{
    float wipe = progress > 0.0 && texture(mask, qt_TexCoord0).r <= progress ? 1.0 : 0.0;
    fragColor = mix(texture(from, qt_TexCoord0), texture(to, qt_TexCoord0), mix(wipe, progress, dissolve)) * qt_Opacity;
}
