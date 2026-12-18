struct Camera {
    viewProjection: mat4x4f,
}

struct Object {
    model: mat4x4f,
    color: vec4f,
}

@group(0) @binding(0) var<uniform> camera: Camera;
@group(1) @binding(0) var<uniform> object: Object;

struct VertexOut {
    @builtin(position) position: vec4f,
    @location(0) normal: vec3f,
}

@vertex fn vs_main(@location(0) position: vec3f, @location(1) normal: vec3f) -> VertexOut {
    var out: VertexOut;
    out.position = camera.viewProjection * object.model * vec4f(position, 1.0);
    out.normal = (object.model * vec4f(normal, 0.0)).xyz;
    return out;
}

@fragment fn fs_main(in: VertexOut) -> @location(0) vec4f {
    let sun = normalize(vec3f(0.4, 1.0, 0.6));
    let light = 0.35 + 0.65 * max(dot(normalize(in.normal), sun), 0.0);
    return vec4f(object.color.rgb * light, object.color.a);
}
