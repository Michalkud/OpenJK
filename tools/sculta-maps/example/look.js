// The film look: lamps, colour grade and set effects matched by eye and by brightness readings to the Falcon interior
// shots of The Empire Strikes Back's asteroid-field scene (cockpit, main hold, engineering, repair pit).
import * as THREE from 'three';

// [plan x, plan y, height, colour, intensity, reach in metres] - few, small pools; the rest stays dark
export const FILM_LAMPS = [
  // the 1977 sets (7th value: shown only in that look): the lit ladder well and the turret
  [800, 1355, 2.1, 0xeef4ff, 0.5, 3.0, true], [800, 1395, 4.9, 0xdfe8ff, 0.35, 2.6, true], [800, 1320, 4.6, 0xfff0e0, 0.4, 2.6, true],
  [812, 1300, 3.9, 0xff5a38, 0.2, 1.8, true],
  // cockpit: warm fill, red console lamps, cold angled strips, blue from space
  [1482, 850, 2.2, 0xffc9a0, 1.31, 3.5], [1452, 780, 1.2, 0xff4a30, 0.95, 2.0], [1512, 780, 1.2, 0xff4a30, 0.71, 2.0],
  [1448, 815, 1.9, 0xcfe6ff, 1.55, 2.6], [1518, 815, 1.9, 0xcfe6ff, 1.55, 2.6], [1482, 700, 1.9, 0x6f8cff, 1.78, 4.0],
  // access corridor, ring corridor, port corridor
  [1420, 940, 2.3, 0xc4cbe6, 1.2, 4.5], [1180, 1140, 2.3, 0xc4cbe6, 1.2, 4.5], [1060, 1300, 2.3, 0xd8d0c4, 1.2, 4.5],
  [1060, 1490, 2.3, 0x9fb2e8, 1.0, 4.5], [950, 1650, 2.3, 0xd8d0c4, 1.0, 4.5], [640, 1630, 2.3, 0x9fb2e8, 1.0, 4.5],
  [520, 1470, 2.3, 0xd8d0c4, 1.0, 4.5], [930, 1140, 2.3, 0xd8d0c4, 1.0, 4], [250, 1400, 2.3, 0xc4cbe6, 1.2, 4.5],
  [450, 1400, 2.3, 0x9fb2e8, 0.8, 4], [320, 1180, 2.3, 0xd8d0c4, 1.0, 4],
  // quad tube, ramp, docking rings
  [830, 1340, 2.4, 0xbcd0ff, 1.6, 3.5], [1220, 1400, 2.3, 0xc8d6ff, 1.2, 4.5], [1420, 1400, 1.0, 0x7f9cff, 1.0, 3.5],
  [120, 1400, 2.0, 0xc8d6ff, 0.8, 3],
  // main hold: a pool over the booth, cold light from the ring corridor, the engineering station, a dim left side
  [720, 1030, 2.25, 0xe2d2bc, 4.5, 4.0], [815, 1140, 1.4, 0x9ab6ff, 4.0, 3.5], [730, 1225, 1.3, 0xff6a48, 1.6, 2.2],
  [760, 1200, 2.0, 0x8fd0a8, 0.8, 2.5], [490, 980, 2.2, 0x8890b8, 2.5, 4], [520, 1220, 2.3, 0xc4b8ac, 2.0, 4],
  // circuit bays, holds, quarters
  [345, 1290, 2.2, 0xffb080, 1.2, 3], [690, 1500, 2.2, 0x8fb0ff, 1.2, 3], [550, 810, 2.3, 0xb8c0dc, 1.8, 4.5],
  [805, 800, 2.3, 0xc8b8a8, 1.5, 4.5], [1060, 870, 2.3, 0x98a8d8, 1.8, 5], [1200, 970, 1.6, 0xffc090, 1.2, 3.5],
  [1220, 1640, 2.3, 0xb8c0dc, 1.8, 5], [1360, 1720, 1.6, 0x98a8d8, 1.5, 4], [380, 1640, 2.0, 0xffc890, 1.8, 4],
  // engineering: blue light rising from the repair pit, cold rim from the engine wall
  [870, 1790, 2.3, 0x7886c0, 3.9, 5.5], [950, 1900, 1.8, 0x8a7a70, 0.8, 3.5],
  [955, 1833, 0.75, 0x5c86ff, 0.2, 4.5], [1000, 1760, 2.1, 0x8aa6ff, 0.1, 3.5], [640, 1810, 1.6, 0x8fb0ff, 5.04, 5.5],
  [820, 1945, 1.4, 0xc0d4ff, 3.68, 5.5], [760, 1760, 2.3, 0x9c94b8, 1.89, 5],
];

// colour multiplied into each texture: the set is darker, cooler and dirtier than the game's clean plates
export const FILM_TINT = {
  wall: '#8a8890', wall_tech: '#85838c', hull: '#77757c', floor: '#706e76', grate: '#84828c', ceil: '#5e5c64',
  pad: '#b0aeb4', pad_detail: '#a8a4a8', cushion: '#a89888', leather: '#a07858', panel: '#8c8a92', trim: '#77757e',
  slotpanel: '#6c7290',
};
export const PROP_TINT = '#a4a0a8';

// world-space blotches, so big surfaces don't read as one clean tile
export const grime = { value: 0 };
export function weather(mat) {
  mat.onBeforeCompile = sh => {
    sh.uniforms.uGrime = grime;
    sh.vertexShader = 'varying vec3 vW;\n' + sh.vertexShader.replace('#include <begin_vertex>',
      '#include <begin_vertex>\n vW = (modelMatrix * vec4(position,1.0)).xyz;');
    sh.fragmentShader = `varying vec3 vW; uniform float uGrime;
      float h3(vec3 p){ return fract(sin(dot(p, vec3(12.9898,78.233,37.719)))*43758.5453); }
      float vn(vec3 p){ vec3 i=floor(p), f=fract(p); f=f*f*(3.-2.*f);
        return mix(mix(mix(h3(i),h3(i+vec3(1,0,0)),f.x), mix(h3(i+vec3(0,1,0)),h3(i+vec3(1,1,0)),f.x), f.y),
                   mix(mix(h3(i+vec3(0,0,1)),h3(i+vec3(1,0,1)),f.x), mix(h3(i+vec3(0,1,1)),h3(i+vec3(1,1,1)),f.x), f.y), f.z); }
    ` + sh.fragmentShader.replace('#include <color_fragment>',
      `#include <color_fragment>
       float g = vn(vW*1.7)*0.55 + vn(vW*7.0)*0.3 + vn(vW*31.0)*0.15;
       float streak = vn(vec3(vW.x*9.0, vW.y*0.8, vW.z*9.0));
       float low = 1.0 - smoothstep(0.0, 0.7, vW.y);
       diffuseColor.rgb *= mix(1.0, (0.55 + 0.8*g) * (0.85 + 0.3*streak) * (1.0 - 0.25*low), uGrime);`);
  };
  mat.customProgramCacheKey = () => 'weather';
}

const fullScreen = 'varying vec2 vUv; void main(){ vUv = uv; gl_Position = vec4(position.xy, 0.0, 1.0); }';

// contact shading from a depth pass, then the film's colour: crushed blacks, blue-violet shadows, grain, vignette
export function createGrade(renderer) {
  const cam = new THREE.OrthographicCamera(-1, 1, 1, -1, 0, 1), quadScene = new THREE.Scene();
  const depth = new THREE.WebGLRenderTarget(1, 1, { depthTexture: new THREE.DepthTexture(1, 1) });
  const depthOnly = new THREE.MeshBasicMaterial({ side: THREE.DoubleSide, colorWrite: false });
  const size = new THREE.Vector2();
  let frame = null;
  const mat = new THREE.ShaderMaterial({
    uniforms: { frameMap: { value: null }, depthMap: { value: depth.depthTexture }, near: { value: 0.05 }, far: { value: 400 },
      aspect: { value: 1 }, focal: { value: 1 }, time: { value: 0 } },
    vertexShader: fullScreen,
    fragmentShader: `
      uniform sampler2D frameMap, depthMap; uniform float near, far, aspect, focal, time; varying vec2 vUv;
      float dist(vec2 uv){ float d = texture2D(depthMap, uv).r; return near*far / (far - d*(far - near)); }
      void main(){
        vec3 c = texture2D(frameMap, vUv).rgb;
        float z = dist(vUv), occ = 0.0, turn = fract(sin(dot(gl_FragCoord.xy, vec2(12.9898,78.233)))*43758.5453)*3.1416;
        for (int i = 0; i < 8; i++) {                       // opposite pairs: flat surfaces cancel out
          float a = turn + float(i)*0.3927, r = (0.06 + 0.05*float(i))*focal/z;
          vec2 o = vec2(cos(a)/aspect, sin(a))*r;
          float za = dist(vUv + o), zb = dist(vUv - o);
          if (abs(z - za) < 0.7 && abs(z - zb) < 0.7) occ += clamp((z - 0.5*(za + zb) - 0.008)*7.0, 0.0, 1.0);
        }
        c *= 1.0 - 0.55*clamp(occ/4.0, 0.0, 1.0);
        float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
        c = mix(vec3(l), c, 0.86);
        c = max(c - 0.012, 0.0)/0.988;
        c = pow(c, vec3(1.14));
        c += vec3(0.006, 0.004, 0.017)*(1.0 - smoothstep(0.0, 0.4, l));
        c *= mix(vec3(1.0), vec3(0.97, 0.99, 1.06), smoothstep(0.25, 0.9, l));
        c *= 1.0 - 0.45*smoothstep(0.3, 0.9, length((vUv - 0.5)*vec2(1.0, 0.85)));
        c += (fract(sin(dot(gl_FragCoord.xy + fract(time)*61.7, vec2(12.9898,78.233)))*43758.5453) - 0.5)*0.028;
        gl_FragColor = vec4(c, 1.0);
      }`,
    depthTest: false, depthWrite: false,
  });
  quadScene.add(new THREE.Mesh(new THREE.PlaneGeometry(2, 2), mat));

  // call after the scene has been drawn to the screen; `hide` are the see-through things that cast no shade
  return function grade(scene, camera, hide, time) {
    renderer.getDrawingBufferSize(size);
    if (!frame || frame.image.width !== size.x || frame.image.height !== size.y) {
      frame?.dispose();
      frame = new THREE.FramebufferTexture(size.x, size.y);
      depth.setSize(size.x >> 1, size.y >> 1);
    }
    renderer.copyFramebufferToTexture(frame);
    const shown = hide.map(o => o.visible), background = scene.background;
    hide.forEach(o => o.visible = false);
    scene.background = null;
    scene.overrideMaterial = depthOnly;
    renderer.setRenderTarget(depth);
    renderer.clear();
    renderer.render(scene, camera);
    renderer.setRenderTarget(null);
    scene.overrideMaterial = null;
    scene.background = background;
    hide.forEach((o, i) => o.visible = shown[i]);
    Object.assign(mat.uniforms.frameMap, { value: frame });
    mat.uniforms.near.value = camera.near; mat.uniforms.far.value = camera.far;
    mat.uniforms.aspect.value = camera.aspect;
    mat.uniforms.focal.value = 0.5/Math.tan(THREE.MathUtils.degToRad(camera.fov)/2);
    mat.uniforms.time.value = time;
    renderer.render(quadScene, cam);
  };
}

function puffTexture() {
  const c = document.createElement('canvas'); c.width = c.height = 64;
  const g = c.getContext('2d'), r = g.createRadialGradient(32, 32, 2, 32, 32, 31);
  r.addColorStop(0, 'rgba(255,255,255,0.55)'); r.addColorStop(1, 'rgba(255,255,255,0)');
  g.fillStyle = r; g.fillRect(0, 0, 64, 64);
  return new THREE.CanvasTexture(c);
}

// steam rising out of the repair pit
export function createSteam(at) {
  const group = new THREE.Group(), map = puffTexture();
  const puffs = Array.from({ length: 22 }, (_, i) => {
    const s = new THREE.Sprite(new THREE.SpriteMaterial({ map, color: 0x4a5a88, transparent: true, depthWrite: false }));
    s.userData = { phase: i/36, x: (Math.random() - 0.5)*1.9, z: (Math.random() - 0.5)*1.3, speed: 0.7 + Math.random()*0.6 };
    group.add(s);
    return s;
  });
  group.position.copy(at);
  group.userData.tick = t => puffs.forEach(s => {
    const u = s.userData, k = (u.phase + t*0.12*u.speed) % 1;
    s.position.set(u.x + Math.sin(t*0.7 + u.phase*20)*0.12*k, 0.15 + k*1.5, u.z);
    s.scale.setScalar(0.3 + k*0.8);
    s.material.opacity = 0.13*Math.sin(Math.PI*k);
  });
  return group;
}

// stars and drifting asteroids outside the canopy
export function createSpace(nose) {
  const group = new THREE.Group(), rand = (a, b) => a + Math.random()*(b - a), v = new THREE.Vector3();
  const p = new Float32Array(3000*3);
  for (let i = 0; i < 3000; i++) { v.randomDirection().multiplyScalar(rand(80, 160)); v.toArray(p, i*3); }
  const stars = new THREE.Points(new THREE.BufferGeometry().setAttribute('position', new THREE.BufferAttribute(p, 3)),
    new THREE.PointsMaterial({ color: 0xc8d0e8, size: 1.3, sizeAttenuation: false }));
  group.add(stars);
  const rockMat = new THREE.MeshLambertMaterial({ color: 0x77706a, emissive: 0x141316, flatShading: true });
  const rocks = Array.from({ length: 26 }, () => {
    const g = new THREE.IcosahedronGeometry(1, 2), pos = g.attributes.position;
    for (let i = 0; i < pos.count; i++) {
      v.fromBufferAttribute(pos, i);
      const n = 1 + 0.35*Math.sin(v.x*3.1 + v.y*1.7)*Math.sin(v.z*2.6 + v.x*1.3) + 0.12*Math.sin(v.y*9 + v.z*7);
      pos.setXYZ(i, v.x*n, v.y*n, v.z*n);
    }
    g.computeVertexNormals();
    const rock = new THREE.Mesh(g, rockMat);
    rock.position.set(nose.x + rand(-22, 22), rand(-9, 12), nose.z - rand(10, 45));
    rock.scale.setScalar(rand(0.4, 2.6));
    rock.userData.spin = [rand(-0.2, 0.2), rand(-0.2, 0.2)];
    group.add(rock);
    return rock;
  });
  const sun = new THREE.DirectionalLight(0xfff2e0, 0);      // lights the rocks only while outside is in view
  group.userData.tick = (t, dt) => rocks.forEach(r => { r.rotation.x += r.userData.spin[0]*dt; r.rotation.y += r.userData.spin[1]*dt; });
  group.userData.sun = sun;
  return group;
}
