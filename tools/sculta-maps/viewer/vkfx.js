// The brother's Vulkan renderer's dynamic glow (code/rd-vulkan: vk_dynamic_glow.cpp, blur.frag, blend.frag), ported.
// Only glow stages (glow maps, lamps) are drawn into a glow buffer, blurred down four halving levels and added.
import * as THREE from 'three';

const BLUR_PASSES = 4;        // VK_NUM_BLUR_PASSES
const BLEND = 0.13;           // r_DynamicGlowIntensity 1.13 - 1

const vertexShader = 'varying vec2 vUv; void main(){ vUv = uv; gl_Position = vec4(position.xy, 0.0, 1.0); }';

export function createVkGlow(renderer) {
  const quadCam = new THREE.OrthographicCamera(-1, 1, 1, -1, 0, 1);
  const quadScene = new THREE.Scene();
  const quad = new THREE.Mesh(new THREE.PlaneGeometry(2, 2));
  quadScene.add(quad);
  const target = (samples = 0, depthBuffer = false) =>
    new THREE.WebGLRenderTarget(1, 1, { type: THREE.HalfFloatType, samples, depthBuffer });
  const main = target(4, true), glow = target(4, true);
  const levels = Array.from({ length: BLUR_PASSES }, () => ({ h: target(), v: target() }));

  const blur = new THREE.ShaderMaterial({
    uniforms: { map: { value: null }, offset: { value: new THREE.Vector2() }, encode: { value: false } },
    vertexShader,
    fragmentShader: `
      uniform sampler2D map; uniform vec2 offset; uniform bool encode; varying vec2 vUv;
      vec3 fetch(vec2 uv){
        vec3 c = texture2D(map, uv).rgb;
        return encode ? sRGBTransferOETF(vec4(clamp(c, 0.0, 1.0), 1.0)).rgb : c;   // the game blends on screen colours
      }
      void main(){
        const float correction = 0.15;
        gl_FragColor = vec4(min(fetch(vUv) * (6.0/16.0 + correction)
          + fetch(vUv + offset) * (5.0/16.0 + correction)
          + fetch(vUv - offset) * (5.0/16.0 + correction), 1.0), 1.0);   // the game's buffers are unorm
      }`,
    depthTest: false, depthWrite: false,
  });
  const composite = new THREE.ShaderMaterial({
    uniforms: { base: { value: main.texture }, ...Object.fromEntries(levels.map((l, i) => [`g${i}`, { value: l.v.texture }])) },
    vertexShader,
    fragmentShader: `
      uniform sampler2D base, g0, g1, g2, g3; varying vec2 vUv;
      void main(){
        gl_FragColor = texture2D(base, vUv);
        #include <tonemapping_fragment>
        #include <colorspace_fragment>
        gl_FragColor.rgb += (texture2D(g0, vUv).rgb + texture2D(g1, vUv).rgb + texture2D(g2, vUv).rgb + texture2D(g3, vUv).rgb) * ${BLEND};   // added on top
      }`,
    depthTest: false, depthWrite: false,
  });

  const size = new THREE.Vector2(), black = new THREE.MeshBasicMaterial({ color: 0x000000, side: THREE.DoubleSide });
  function resize() {
    renderer.getDrawingBufferSize(size);
    if (main.width === size.x && main.height === size.y) return;
    main.setSize(size.x, size.y); glow.setSize(size.x, size.y);
    let w = size.x, h = size.y;
    for (const l of levels) { w = Math.max(1, w >> 1); h = Math.max(1, h >> 1); l.h.setSize(w, h); l.v.setSize(w, h); }
  }
  function pass(material, out) { quad.material = material; renderer.setRenderTarget(out); renderer.render(quadScene, quadCam); }

  function drawGlowStages(scene, camera) {
    const restore = [], background = scene.background;
    scene.traverseVisible(o => {
      if (o.isMesh) { restore.push([o, o.material]); o.material = o.userData.glowMat ?? black; }
      else if (o.isPoints || o.isLine) { restore.push([o, null]); }
    });
    restore.forEach(([o, m]) => { if (!m) o.visible = false; });
    scene.background = null;
    const color = renderer.getClearColor(new THREE.Color()), alpha = renderer.getClearAlpha();
    renderer.setClearColor(0x000000, 1);
    renderer.setRenderTarget(glow);
    renderer.render(scene, camera);
    renderer.setClearColor(color, alpha);
    scene.background = background;
    restore.forEach(([o, m]) => { if (m) o.material = m; else o.visible = true; });
  }

  // draws what is visible now, between the screen fractions x0 and x1
  return function render(scene, camera, x0 = 0, x1 = 1) {
    resize();
    renderer.setRenderTarget(main);
    renderer.render(scene, camera);
    drawGlowStages(scene, camera);
    let source = glow;
    levels.forEach((l, i) => {
      blur.uniforms.map.value = source.texture; blur.uniforms.encode.value = i === 0;
      blur.uniforms.offset.value.set(1.2 / l.h.width, 0); pass(blur, l.h);
      blur.uniforms.map.value = l.h.texture; blur.uniforms.encode.value = false;
      blur.uniforms.offset.value.set(0, 1.2 / l.v.height); pass(blur, l.v);
      source = l.v;
    });
    renderer.setScissorTest(true);
    renderer.setScissor(x0 * innerWidth, 0, (x1 - x0) * innerWidth, innerHeight);
    pass(composite, null);
    renderer.setScissorTest(false);
  };
}
