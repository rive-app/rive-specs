// The least a headset scene can be: one turning cube in front of the wearer,
// drawn once into each view with no multisampling and no flat panel. For
// telling what a host costs by itself from what a scene adds.
import { Context, Layout } from "rive/host";
import { Mat4 } from "rive/mat4";
import { Renderer } from "rive/renderer";
import { Vector } from "rive/vector";
import {
    GPUBindGroup, GPUBindGroupUBO, GPUBuffer, GPUColorAttachment, GPUColorTargetDesc,
    GPUDepthStencilDesc, GPUPassDesc, GPUPipeline, GPUPipelineDesc, GPURenderPass, GPUShaderModule,
    GPUTexture, GPUTextureDesc, GPUTextureView, GPUVertexAttribute, GPUVertexBufferLayout,
} from "rive/gpu";
import { BufferUsage, CompareFunction, CullMode, LoadOp, StoreOp, TextureFormat, VertexFormat } from "rive/gpu_enums";
import { XRSessionState, XRViews } from "rive/xr";

const SETTLE: f32 = 0.8;    // seconds of session before the cube is placed
const SIZE: f32 = 0.12;     // the cube's half size, meters

export class Basic extends Layout {
    views: XRViews? = null;
    shader: GPUShaderModule? = null;
    pipeline: GPUPipeline? = null;
    cube: GPUBuffer? = null;
    cameras: Array<GPUBuffer> = [];
    cameraGroups: Array<GPUBindGroup> = [];
    cameraBytes: ArrayBuffer = new ArrayBuffer(64);
    object: GPUBuffer = new GPUBuffer(BufferUsage.uniform, 80);
    objectGroup: GPUBindGroup? = null;
    objectData: Float32Array = new Float32Array(20);
    depth: GPUTexture? = null;
    depthView: GPUTextureView? = null;
    color: GPUColorAttachment = new GPUColorAttachment();
    passDesc: GPUPassDesc = new GPUPassDesc();
    pass: GPURenderPass = new GPURenderPass(0);
    viewProjection: Mat4 = Mat4.identity();
    at: Vector = Vector(0, 0, -1);
    placed: bool = false;
    seen: f32 = 0;
    time: f32 = 0;

    override init(context: Context): bool {
        this.shader = context.shader("scene");
        let vertices = cubeVertices();
        this.cube = new GPUBuffer(BufferUsage.vertex, <u32>vertices.byteLength, vertices.buffer, true);
        this.passDesc.color = [this.color];
        let views = context.xrViews();
        if (views == null) {
            context.log("xr_basic needs a headset: nothing to draw on a flat host");
            return true;
        }
        this.views = views;
        views.panel.visible = false;
        return true;
    }

    override draw(renderer: Renderer): void {}

    override advance(seconds: f64): bool {
        this.time += <f32>seconds;
        let views = this.views;
        if (views == null || views.state < XRSessionState.visible || views.length == 0) {
            this.placed = false;
            this.seen = 0;
            return true;
        }
        this.seen += <f32>seconds;
        // A session's first poses can be from before the headset knows where
        // it is.
        if (!this.placed && this.seen > SETTLE) {
            let head = views.at(0).pose;
            let f = head.forward();
            let p = head.position;
            // Straight down the gaze, a meter off, wherever that points.
            if (isFinite(p.x + p.y + p.z + f.x + f.y + f.z)) {
                this.at = Vector(p.x + f.x, p.y + f.y, p.z + f.z);
                this.placed = true;
            }
        }
        return true;
    }

    override xrSessionChanged(views: XRViews): void {
        let shader = this.shader;
        if (views.length == 0 || shader == null) {
            return;
        }
        let first = views.at(0).target;
        let depth = this.depth;
        if (this.pipeline != null && depth != null && depth.width == first.width && depth.height == first.height &&
            <u32>this.cameras.length == views.length) {
            return;
        }
        if (depth != null) {
            depth.release();
        }
        let image = new GPUTextureDesc();
        image.width = first.width;
        image.height = first.height;
        image.format = TextureFormat.depth32float;
        image.renderTarget = true;
        let made = new GPUTexture(image);
        this.depth = made;
        this.depthView = made.view();
        let layout = new GPUVertexBufferLayout();
        layout.stride = 24;
        layout.attributes = [
            new GPUVertexAttribute(VertexFormat.float3, 0, 0),
            new GPUVertexAttribute(VertexFormat.float3, 1, 12),
        ];
        let depthState = new GPUDepthStencilDesc();
        depthState.format = TextureFormat.depth32float;
        depthState.compare = CompareFunction.less;
        depthState.write = true;
        let target = new GPUColorTargetDesc();
        target.format = <TextureFormat>first.format;
        let desc = new GPUPipelineDesc();
        desc.vertexModule = shader;
        desc.fragmentModule = shader;
        desc.colorTargets = [target];
        desc.vertexBuffers = [layout];
        desc.depthStencil = depthState;
        desc.cullMode = CullMode.back;
        let pipeline = new GPUPipeline(desc);
        this.pipeline = pipeline;
        this.objectGroup = new GPUBindGroup(pipeline.getBindGroupLayout(1), [new GPUBindGroupUBO(0, this.object)]);
        this.cameras = [];
        this.cameraGroups = [];
        for (let i: u32 = 0; i < views.length; i++) {
            let buffer = new GPUBuffer(BufferUsage.uniform, 64);
            this.cameras.push(buffer);
            this.cameraGroups.push(new GPUBindGroup(pipeline.getBindGroupLayout(0), [new GPUBindGroupUBO(0, buffer)]));
        }
    }

    override xrDraw(views: XRViews): void {
        let pipeline = this.pipeline, cube = this.cube, group = this.objectGroup;
        if (pipeline == null || cube == null || group == null || !this.placed ||
            views.state < XRSessionState.visible || views.length != <u32>this.cameras.length) {
            return;
        }
        // Every buffer is written before any pass opens.
        let d = this.objectData;
        let c = Mathf.cos(this.time * 0.8) * SIZE, s = Mathf.sin(this.time * 0.8) * SIZE;
        d[0] = c; d[1] = 0; d[2] = -s; d[3] = 0;
        d[4] = 0; d[5] = SIZE; d[6] = 0; d[7] = 0;
        d[8] = s; d[9] = 0; d[10] = c; d[11] = 0;
        d[12] = this.at.x; d[13] = this.at.y; d[14] = this.at.z; d[15] = 1;
        d[16] = 0.25; d[17] = 0.55; d[18] = 1; d[19] = 1;
        this.object.update(0, d.buffer);
        for (let i: u32 = 0; i < views.length; i++) {
            let view = views.at(i);
            Mat4.multiply(this.viewProjection, view.projection, view.viewMatrix);
            this.viewProjection.writeToBuffer(this.cameraBytes, 0);
            this.cameras[i].update(0, this.cameraBytes);
        }
        let color = this.color;
        color.loadOp = LoadOp.clear;
        color.clearA = 0;
        color.storeOp = StoreOp.store;
        let desc = this.passDesc;
        desc.depthView = this.depthView;
        desc.depthLoadOp = LoadOp.clear;
        desc.depthStoreOp = StoreOp.discard;
        for (let i: u32 = 0; i < views.length; i++) {
            // A null color view draws straight into the view's own image.
            let pass = views.at(i).target.beginRenderPass(desc, this.pass);
            pass.setPipeline(pipeline);
            pass.setVertexBuffer(0, cube);
            pass.setBindGroup(0, this.cameraGroups[i]);
            pass.setBindGroup(1, group);
            pass.draw(36);
            pass.finish();
        }
    }
}

// 36 vertices of a cube from -1 to 1: position, then normal.
function cubeVertices(): Float32Array {
    let corners: StaticArray<f32> = [-1, -1, 1, -1, 1, 1, -1, -1, 1, 1, -1, 1];
    let out = new Float32Array(36 * 6);
    let vertex = 0;
    for (let face = 0; face < 6; face++) {
        let axis = face >> 1;
        let u = (axis + 1) % 3;
        let v = (axis + 2) % 3;
        let sign: f32 = (face & 1) == 0 ? 1 : -1;
        for (let k = 0; k < 6; k++) {
            let p = vertex * 6;
            out[p + axis] = sign;
            // Mirrored on the far face so every face winds counter clockwise.
            out[p + u] = corners[k * 2] * sign;
            out[p + v] = corners[k * 2 + 1];
            out[p + 3 + axis] = sign;
            vertex++;
        }
    }
    return out;
}
