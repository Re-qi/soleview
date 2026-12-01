#version 440

layout(location = 0) in vec2 viewportUv;
layout(location = 0) out vec4 color;
layout(std140, binding = 0) uniform View {
    vec4 destination;
    vec4 viewport;
    vec4 backgroundA;
    vec4 backgroundB;
    vec4 indicatorA;
    vec4 indicatorB;
} view;
layout(binding = 1) uniform sampler2D sourceImage;

void main()
{
    vec2 pos = viewportUv * view.viewport.xy;
    vec2 cell = floor(pos / view.viewport.z);
    float alternate = mod(cell.x + cell.y, 2.0);
    vec3 background = mix(view.backgroundA.rgb, view.backgroundB.rgb, alternate);
    vec2 uv = (pos - view.destination.xy) / view.destination.zw;
    if (all(greaterThanEqual(uv, vec2(0))) && all(lessThan(uv, vec2(1)))) {
        vec4 source = texture(sourceImage, uv);
        vec3 inside = mix(view.indicatorA.rgb, view.indicatorB.rgb, alternate);
        vec3 foreground = source.rgb * mix(source.a, 1.0, view.viewport.w);
        color = vec4(foreground + (1.0 - source.a) * inside, 1.0);
    } else {
        color = vec4(background, 1.0);
    }
}
