import { Color } from "rive/color";
import { Context, Layout } from "rive/host";
import { Mat4 } from "rive/mat4";
import { Paint } from "rive/paint";
import { Path } from "rive/path";
import { Renderer } from "rive/renderer";
import { Vector } from "rive/vector";
import {
    GPUBindGroup,
    GPUBindGroupUBO,
    GPUBuffer,
    GPUColorAttachment,
    GPUColorTargetDesc,
    GPUDepthStencilDesc,
    GPUPassDesc,
    GPUPipeline,
    GPUPipelineDesc,
    GPURenderPass,
    GPUShaderModule,
    GPUTexture,
    GPUTextureDesc,
    GPUTextureView,
    GPUVertexAttribute,
    GPUVertexBufferLayout,
} from "rive/gpu";
import { BufferUsage, CompareFunction, CullMode, StoreOp, TextureFormat, VertexFormat } from "rive/gpu_enums";
import { Quat } from "rive/quat";
import { XRInput, XRJoint, XRSessionState, XRSpace, XRView, XRViews, kXRJointCount, kXRJointFloats } from "rive/xr";

// Boxes enough for the world's markers and two hands with every joint.
const kBoxes = 96;
const kArm: f32 = 0.08;
const kThick: f32 = 0.006;
const kStanding: f32 = 1.6;
const kSamples: u32 = 4;

class Camera {
    bytes: ArrayBuffer = new ArrayBuffer(64);
    buffer: GPUBuffer = new GPUBuffer(BufferUsage.uniform, 64);
    group: GPUBindGroup;

    constructor(pipeline: GPUPipeline) {
        this.group = new GPUBindGroup(pipeline.getBindGroupLayout(0), [new GPUBindGroupUBO(0, this.buffer)]);
    }
}

class Box {
    // The model matrix, then the color.
    data: Float32Array = new Float32Array(20);
    buffer: GPUBuffer = new GPUBuffer(BufferUsage.uniform, 80);
    group: GPUBindGroup;

    constructor(pipeline: GPUPipeline) {
        this.group = new GPUBindGroup(pipeline.getBindGroupLayout(1), [new GPUBindGroupUBO(0, this.buffer)]);
    }
}

/// A rig for checking a headset's poses by eye. Nothing here moves by itself,
/// so anything that swims, lags or points the wrong way is the host's doing.
///
/// At the floor origin: a red bar along +X (the wearer's right at the
/// start), a green bar up +Y and a blue bar along +Z (behind them). A white
/// cube floats two meters ahead, down -Z.
///
/// On each hand or controller: the same three bars at its grip, and a yellow
/// beam along its aim that turns red while pressed. The beam should meet the
/// panel exactly at the host's cursor. A controller also has a small box
/// its stick slides and its buttons color, and ticks as its trigger goes
/// down. A tracked hand also has a box at each
/// of its joints, which should sit inside the real hand.
export class Hands extends Layout {
    shader: GPUShaderModule? = null;
    pipeline: GPUPipeline? = null;
    cube: GPUBuffer? = null;
    cameras: Array<Camera> = [];
    // Each view draws into samples of its own, then resolves into its image.
    // One between them loses the first view's pass on Chrome's software renderer.
    samples: Array<GPUTexture> = [];
    samplesViews: Array<GPUTextureView> = [];
    depth: GPUTexture? = null;
    depthView: GPUTextureView? = null;
    boxes: Array<Box> = [];
    used: i32 = 0;
    wasDown: Array<bool> = [];
    color: GPUColorAttachment = new GPUColorAttachment();
    passDesc: GPUPassDesc = new GPUPassDesc();
    pass: GPURenderPass = new GPURenderPass(0);
    viewProjection: Mat4 = Mat4.identity();
    frame: Mat4 = Mat4.identity();
    local: Mat4 = Mat4.identity();
    world: Mat4 = Mat4.identity();
    jointFloats: Float32Array = new Float32Array(kXRJointCount * kXRJointFloats);
    card: Path = new Path();
    cardPaint: Paint = new Paint();

    override init(context: Context): bool {
        let shader = context.shader("scene");
        if (shader == null) {
            return false;
        }
        this.shader = shader;
        let vertices = cubeVertices();
        this.cube = new GPUBuffer(BufferUsage.vertex, <u32>vertices.byteLength, vertices.buffer, true);
        this.passDesc.color = [this.color];
        this.cardPaint.color = Color.rgba(20, 24, 40, 200);
        let views = context.xrViews();
        if (views == null) {
            context.log("xr_hands needs a headset: nothing to draw on a flat host");
            return true;
        }
        views.near = 0.02;
        views.far = 50;
        views.panel.resize(0.6, 0.6);
        return true;
    }

    override resize(width: f64, height: f64, scale: f64): void {
        let path = this.card;
        path.reset();
        path.moveTo(Vector.xy(0, 0));
        path.lineTo(Vector.xy(<f32>width, 0));
        path.lineTo(Vector.xy(<f32>width, <f32>height));
        path.lineTo(Vector.xy(0, <f32>height));
        path.close();
    }

    // The panel is a plain dark card, something for the beams to land on.
    override draw(renderer: Renderer): void {
        renderer.drawPath(this.card, this.cardPaint);
    }

    override xrSessionChanged(views: XRViews): void {
        let shader = this.shader;
        if (views.length == 0 || shader == null) {
            return;
        }
        let first = views.at(0);
        // A change of attention is no reason to build it all again.
        if (this.pipeline != null && <u32>this.cameras.length == views.length &&
            this.samples[0].width == first.target.width && this.samples[0].height == first.target.height) {
            return;
        }
        let image = new GPUTextureDesc();
        image.width = first.target.width;
        image.height = first.target.height;
        image.format = <TextureFormat>first.target.format;
        image.renderTarget = true;
        image.sampleCount = kSamples;
        this.samples = [];
        this.samplesViews = [];
        for (let i: u32 = 0; i < views.length; i++) {
            let samples = new GPUTexture(image);
            this.samples.push(samples);
            this.samplesViews.push(samples.view());
        }
        image.format = TextureFormat.depth32float;
        let depth = new GPUTexture(image);
        this.depth = depth;
        this.depthView = depth.view();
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
        target.format = <TextureFormat>first.target.format;
        let desc = new GPUPipelineDesc();
        desc.vertexModule = shader;
        desc.fragmentModule = shader;
        desc.colorTargets = [target];
        desc.vertexBuffers = [layout];
        desc.depthStencil = depthState;
        desc.cullMode = CullMode.back;
        desc.sampleCount = kSamples;
        let pipeline = new GPUPipeline(desc);
        this.pipeline = pipeline;
        this.cameras = [];
        this.boxes = [];
        for (let i: u32 = 0; i < views.length; i++) {
            this.cameras.push(new Camera(pipeline));
        }
        for (let i = 0; i < kBoxes; i++) {
            this.boxes.push(new Box(pipeline));
        }
    }

    override xrDraw(views: XRViews): void {
        if (views.state < XRSessionState.visible || views.length != <u32>this.cameras.length) {
            return;
        }
        // Every buffer is written before any pass opens.
        this.used = 0;
        // The floor is at the origin, or a standing height below it where
        // the host has no floor and starts from the head.
        let floor: f32 = views.space == XRSpace.floor ? 0 : -kStanding;
        let m = this.frame.m;
        for (let i = 0; i < 16; i++) {
            m[i] = i % 5 == 0 ? 1 : 0;
        }
        m[13] = floor;
        this.axes(0.3, 0.01);
        this.box(0, 1, -2, 0.05, 0.05, 0.05, 1, 1, 1);
        let inputs = views.inputs;
        for (let i: u32 = 0; i < inputs.length; i++) {
            this.hand(inputs.at(i));
        }
        for (let i: u32 = 0; i < views.length; i++) {
            this.drawView(views.at(i), i);
        }
    }

    // A box at every joint of a tracked hand, as big as the hand is there
    // and turned as the joint is: fingertips white, the palm green, the
    // wrist blue and the rest skin.
    private joints(input: XRInput): void {
        let joints = this.jointFloats;
        if (!input.joints(joints)) {
            return;
        }
        for (let i = 0; i < kXRJointCount; i++) {
            let at = i * kXRJointFloats;
            Mat4.fromPoseInto(this.frame,
                Vector(joints[at], joints[at + 1], joints[at + 2]),
                Quat(joints[at + 3], joints[at + 4], joints[at + 5], joints[at + 6]));
            let half = Mathf.max(joints[at + 7], 0.004);
            let tip = i == <i32>XRJoint.thumbTip || (i > <i32>XRJoint.thumbTip && (i - 5) % 5 == 0);
            if (i == <i32>XRJoint.palm) {
                this.box(0, 0, 0, half, half * 0.5, half, 0.2, 0.85, 0.3);
            } else if (i == <i32>XRJoint.wrist) {
                this.box(0, 0, 0, half, half * 0.5, half, 0.2, 0.4, 1);
            } else if (tip) {
                this.box(0, 0, 0, half, half, half, 1, 1, 1);
            } else {
                this.box(0, 0, 0, half, half, half, 0.9, 0.7, 0.55);
            }
        }
    }

    private hand(input: XRInput): void {
        this.joints(input);
        let grip = input.grip;
        if (grip != null) {
            grip.matrixInto(this.frame);
            let arm = kArm * (1 + input.squeeze);
            this.axes(arm, kThick);
            // The stick slides a box over the grip. Buttons color it: stick
            // blue, lower red, upper green, menu white.
            let stick = input.stick;
            let white: f32 = input.menuButton ? 1 : 0.3;
            this.box(stick.x * 0.04, 0.05, -stick.y * 0.04, 0.008, 0.008, 0.008,
                input.primaryButton ? 1 : white,
                input.secondaryButton ? 1 : white,
                input.stickPressed ? 1 : white);
        }
        // A tick in the hand as the trigger goes down.
        let down = input.select > 0.5;
        let slot = <i32>input.index;
        while (this.wasDown.length <= slot) {
            this.wasDown.push(false);
        }
        if (down && !this.wasDown[slot]) {
            input.vibrate(0.6, 0.04);
        }
        this.wasDown[slot] = down;
        let aim = input.aim;
        if (aim != null) {
            aim.matrixInto(this.frame);
            // Three meters down the aim's -Z, from its origin.
            let pressed = input.select > 0.5;
            this.box(0, 0, -1.5, 0.002, 0.002, 1.5, 1, pressed ? 0.1 : 0.9, 0.1);
        }
    }

    // A bar from the frame's origin along each of its axes: X red, Y green,
    // Z blue.
    private axes(length: f32, thick: f32): void {
        let half = length / 2;
        this.box(half, 0, 0, half, thick, thick, 0.95, 0.15, 0.15);
        this.box(0, half, 0, thick, half, thick, 0.15, 0.85, 0.2);
        this.box(0, 0, half, thick, thick, half, 0.2, 0.35, 1);
    }

    // A box centered at x, y, z of the current frame, with these half sizes.
    private box(x: f32, y: f32, z: f32, hx: f32, hy: f32, hz: f32, r: f32, g: f32, b: f32): void {
        if (this.used >= this.boxes.length) {
            return;
        }
        let m = this.local.m;
        m[0] = hx; m[1] = 0; m[2] = 0; m[3] = 0;
        m[4] = 0; m[5] = hy; m[6] = 0; m[7] = 0;
        m[8] = 0; m[9] = 0; m[10] = hz; m[11] = 0;
        m[12] = x; m[13] = y; m[14] = z; m[15] = 1;
        Mat4.multiply(this.world, this.frame, this.local);
        let box = this.boxes[this.used++];
        let w = this.world.m;
        for (let i = 0; i < 16; i++) {
            box.data[i] = w[i];
        }
        box.data[16] = r;
        box.data[17] = g;
        box.data[18] = b;
        box.data[19] = 1;
        box.buffer.update(0, box.data.buffer);
    }

    private drawView(view: XRView, index: u32): void {
        let pipeline = this.pipeline;
        let cube = this.cube;
        if (pipeline == null || cube == null) {
            return;
        }
        Mat4.multiply(this.viewProjection, view.projection, view.viewMatrix);
        let camera = this.cameras[index];
        this.viewProjection.writeToBuffer(camera.bytes, 0);
        camera.buffer.update(0, camera.bytes);

        // Drawn with samples of its own, which the host's images have not.
        let resolved = view.target.view;
        if (resolved == null) {
            return;
        }
        this.color.view = this.samplesViews[index];
        this.color.resolveTarget = resolved;
        this.color.storeOp = StoreOp.discard;
        let desc = this.passDesc;
        desc.depthView = this.depthView;
        let pass = view.target.beginRenderPass(desc, this.pass);
        pass.setPipeline(pipeline);
        pass.setVertexBuffer(0, cube);
        pass.setBindGroup(0, camera.group);
        for (let i = 0; i < this.used; i++) {
            pass.setBindGroup(1, this.boxes[i].group);
            pass.draw(36);
        }
        pass.finish();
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
