// Trusted GLB viewer. It loads a vetted model from the artifact host and
// provides the interaction the Display Host contract promises: orbit, zoom,
// focus, per-part visibility and glTF animation playback. The model never
// reaches the native renderer, and nothing here exposes host capabilities
// to the asset.

import * as THREE from "three";
import { OrbitControls } from "three/addons/controls/OrbitControls.js";
import { GLTFLoader } from "three/addons/loaders/GLTFLoader.js";

const params = new URLSearchParams(window.location.search);
const modelUrl = params.get("model") || "";
const viewer = {
  frames: 0,
  startedAt: performance.now(),
  firstFrame: 0,
  running: true,
  raf: 0,
  lastSample: 0,
  samples: 0,
  fps: 0,
  times: [],
  parts: 0,
  triangles: 0,
  playing: true
};

const errorBox = document.getElementById("error");
const subtitle = document.getElementById("subtitle");
const stats = document.getElementById("stats");
const partsBox = document.getElementById("parts");

function fail(message) {
  errorBox.style.display = "flex";
  errorBox.textContent = message;
  subtitle.textContent = "failed";
  if (window.__klina) {
    window.__klina.post({ action: "error", message: String(message) });
  }
}

if (!/^klina-display:\/\/artifact\//.test(modelUrl)) {
  fail("viewer needs a klina-display://artifact/ model URL");
}

const renderer = new THREE.WebGLRenderer({ antialias: true, alpha: true });
renderer.setPixelRatio(1);
renderer.setSize(window.innerWidth, window.innerHeight, true);
renderer.setClearColor(0x000000, 0);
renderer.toneMapping = THREE.ACESFilmicToneMapping;
renderer.toneMappingExposure = 1.05;
document.body.appendChild(renderer.domElement);

const scene = new THREE.Scene();
scene.fog = new THREE.FogExp2(0x060c13, 0.055);

const camera = new THREE.PerspectiveCamera(
  38, window.innerWidth / window.innerHeight, 0.05, 200);
camera.position.set(3.4, 2.2, 4.4);

const controls = new OrbitControls(camera, renderer.domElement);
controls.enableDamping = true;
controls.dampingFactor = 0.06;
controls.panSpeed = 0.6;
controls.minDistance = 0.8;
controls.maxDistance = 24;

// Input replayed by the Display Host has no live pointer for the browser to
// capture. Keep real pointer capture intact and let replayed drags through.
const canvas = renderer.domElement;
const nativeSetCapture = canvas.setPointerCapture.bind(canvas);
const nativeReleaseCapture = canvas.releasePointerCapture.bind(canvas);
canvas.setPointerCapture = function (id) {
  try { nativeSetCapture(id); } catch (error) { }
};
canvas.releasePointerCapture = function (id) {
  try { nativeReleaseCapture(id); } catch (error) { }
};

scene.add(new THREE.HemisphereLight(0xbfe0ff, 0x0a1624, 1.35));
const key = new THREE.DirectionalLight(0xffffff, 2.0);
key.position.set(4, 6, 5);
scene.add(key);
const rim = new THREE.DirectionalLight(0x6fc8ff, 1.4);
rim.position.set(-5, 2, -4);
scene.add(rim);

const grid = new THREE.GridHelper(16, 32, 0x2a4a63, 0x16293a);
grid.material.transparent = true;
grid.material.opacity = 0.55;
grid.position.y = -1.05;
scene.add(grid);

let mixer = null;
let modelRoot = null;
let wireframe = false;
const partButtons = [];

function refreshStats() {
  stats.textContent =
    viewer.parts + " parts · " + viewer.triangles + " tris · " +
    Math.round(viewer.fps) + " fps" +
    (wireframe ? " · wireframe" : "") +
    (viewer.playing ? "" : " · paused");
}

function describeParts(root) {
  const parts = root.children.filter(function (child) {
    return child.name && child.name !== "grid";
  });
  if (parts.length === 0) {
    // Single-mesh assets still deserve one toggle.
    parts.push(root);
  }
  viewer.parts = parts.length;
  for (const part of parts) {
    const name = part.name || "model";
    const button = document.createElement("button");
    button.textContent = name;
    button.title = name;
    button.addEventListener("click", function () {
      part.visible = !part.visible;
      button.classList.toggle("off", !part.visible);
      refreshStats();
    });
    partButtons.push({ button: button, part: part });
    partsBox.appendChild(button);
  }
}

function togglePart(index) {
  const entry = partButtons[index];
  if (entry) {
    entry.button.click();
  }
}

function setWireframe(next) {
  wireframe = !!next;
  if (modelRoot) {
    modelRoot.traverse(function (object) {
      if (object.isMesh && object.material) {
        const materials = Array.isArray(object.material)
          ? object.material : [object.material];
        for (const material of materials) {
          material.wireframe = wireframe;
        }
      }
    });
  }
  document.getElementById("wire").classList.toggle("off", wireframe);
}

function toggleAnimation() {
  viewer.playing = !viewer.playing;
  document.getElementById("anim").textContent =
    viewer.playing ? "pause anim" : "play anim";
  refreshStats();
}

function frameModel(root) {
  const box = new THREE.Box3().setFromObject(root);
  if (box.isEmpty()) {
    return;
  }
  const size = box.getSize(new THREE.Vector3());
  const center = box.getCenter(new THREE.Vector3());
  const radius = Math.max(size.x, size.y, size.z) * 0.5;
  const distance = radius / Math.sin(THREE.MathUtils.degToRad(camera.fov * 0.5));
  const direction = new THREE.Vector3(0.72, 0.42, 0.95).normalize();
  camera.position.copy(center).addScaledVector(direction, distance * 1.15);
  camera.near = Math.max(0.01, distance / 200);
  camera.far = distance * 50;
  camera.updateProjectionMatrix();
  controls.target.copy(center);
  controls.update();
  return center;
}

function countTriangles(root) {
  let triangles = 0;
  root.traverse(function (object) {
    if (object.isMesh && object.geometry) {
      const geometry = object.geometry;
      if (geometry.index) {
        triangles += geometry.index.count / 3;
      } else if (geometry.attributes.position) {
        triangles += geometry.attributes.position.count / 3;
      }
    }
  });
  return Math.round(triangles);
}

const loader = new GLTFLoader();
loader.load(
  modelUrl,
  function (gltf) {
    modelRoot = gltf.scene;
    scene.add(modelRoot);
    describeParts(modelRoot);
    viewer.triangles = countTriangles(modelRoot);
    frameModel(modelRoot);
    if (gltf.animations && gltf.animations.length > 0) {
      mixer = new THREE.AnimationMixer(modelRoot);
      for (const clip of gltf.animations) {
        mixer.clipAction(clip).setLoop(THREE.LoopRepeat).play();
      }
    }
    subtitle.textContent = modelUrl.replace(/^klina-display:\/\/artifact\//, "");
    refreshStats();
    if (window.__klina) {
      window.__klina.post({ action: "ready" });
    }
  },
  function (event) {
    if (event && event.total) {
      subtitle.textContent = "loading " +
        Math.round((event.loaded / event.total) * 100) + "%";
    }
  },
  function (error) {
    fail("GLB load failed: " + (error && error.message ? error.message : error));
  }
);

document.getElementById("wire").addEventListener("click", function () {
  setWireframe(!wireframe);
});

document.getElementById("focus").addEventListener("click", function () {
  if (modelRoot) {
    frameModel(modelRoot);
  }
});

document.getElementById("anim").addEventListener("click", function () {
  toggleAnimation();
});

// Keyboard shortcuts mirror the buttons so input forwarded by the host can
// drive the view without depending on button geometry.
document.addEventListener("keydown", function (event) {
  if (!modelRoot) {
    return;
  }
  if (event.key === "w" || event.key === "W") {
    setWireframe(!wireframe);
  } else if (event.key === "f" || event.key === "F") {
    frameModel(modelRoot);
  } else if (event.key === " " || event.key === "p" || event.key === "P") {
    toggleAnimation();
    event.preventDefault();
  } else if (/^[1-9]$/.test(event.key)) {
    togglePart(Number(event.key) - 1);
  }
});

function applySize(width, height, dpr) {
  const ratio = dpr > 0 ? dpr : 1;
  renderer.setPixelRatio(ratio);
  renderer.setSize(width / ratio, height / ratio, true);
  camera.aspect = width / height;
  camera.updateProjectionMatrix();
}

const clock = new THREE.Clock();

function tick(time) {
  if (!viewer.running) {
    return;
  }
  const delta = clock.getDelta();
  if (mixer && viewer.playing) {
    mixer.update(delta);
  }
  controls.update();
  renderer.render(scene, camera);
  const interval = viewer.lastSample ? time - viewer.lastSample : 16;
  viewer.times.push(interval);
  if (viewer.times.length > 120) {
    viewer.times.shift();
  }
  viewer.lastSample = time;
  viewer.frames += 1;
  viewer.samples += 1;
  if (!viewer.firstFrame) {
    viewer.firstFrame = time - viewer.startedAt;
  }
  viewer.raf = requestAnimationFrame(tick);
}

function start() {
  if (viewer.raf) {
    return;
  }
  viewer.running = true;
  viewer.lastSample = 0;
  clock.getDelta();
  viewer.raf = requestAnimationFrame(tick);
}

function stop() {
  viewer.running = false;
  if (viewer.raf) {
    cancelAnimationFrame(viewer.raf);
    viewer.raf = 0;
  }
}

window.__klinaStatus = function () {
  const sorted = viewer.times.slice().sort((a, b) => a - b);
  const p50 = sorted.length ? sorted[Math.floor(sorted.length * 0.5)] : 0;
  // A stall, not a literal vsync miss: an occluded WKWebView throttles rAF by
  // design, and a briefly visible one can straddle 60 Hz and 30 Hz in one
  // window. Judge against p75 with a 50 ms floor.
  const p75 = sorted.length ? sorted[Math.floor(sorted.length * 0.75)] : 0;
  const baseline = Math.max(50, p75 * 1.75, 16.7);
  let dropped = 0;
  for (const interval of viewer.times) {
    if (interval > baseline) {
      dropped += 1;
    }
  }
  return {
    frames: viewer.frames,
    first_frame_ms: viewer.firstFrame,
    fps: viewer.fps,
    frame_p50_ms: p50,
    frame_p95_ms: sorted.length ? sorted[Math.floor(sorted.length * 0.95)] : 0,
    dropped_frames: dropped,
    parts: viewer.parts,
    parts_visible: partButtons.filter(function (entry) {
      return entry.part.visible;
    }).length,
    wireframe: wireframe,
    playing: viewer.playing
  };
};

setInterval(function () {
  viewer.fps = viewer.samples * 2;
  viewer.samples = 0;
  refreshStats();
}, 500);

const initialRatio = window.devicePixelRatio || 1;
applySize(window.innerWidth * initialRatio, window.innerHeight * initialRatio,
          initialRatio);
if (window.__klinaHost) {
  window.__klinaHost.onResize(function (width, height, dpr) {
    applySize(width, height, dpr);
  });
  window.__klinaHost.onPause(stop);
  window.__klinaHost.onResume(start);
}
start();
