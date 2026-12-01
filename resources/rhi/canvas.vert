#version 440

layout(location = 0) out vec2 viewportUv;

void main()
{
    // Fullscreen triangle in D3D clip space. UV is in top-left viewport coordinates.
    const vec2 corners[3] = vec2[3](vec2(-1, 1), vec2(-1, -3), vec2(3, 1));
    vec2 point = corners[gl_VertexIndex];
    gl_Position = vec4(point, 0, 1);
    viewportUv = point * vec2(0.5, -0.5) + 0.5;
}
