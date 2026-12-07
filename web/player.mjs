const screen = document.getElementById('screen');
const stats = document.getElementById('stats');
const state = document.getElementById('state');
const pause = document.getElementById('pause');
const step = document.getElementById('step');
const reset = document.getElementById('reset');
const keyActions = new Map([
  ['ArrowLeft', 0], ['a', 0], ['ArrowRight', 1], ['d', 1],
  ['ArrowUp', 2], ['w', 2], [' ', 2], ['p', 3], ['Enter', 4],
]);
if (screen.dataset.keyboardProfile === 'vibepod-gamepad-v1') {
  for (const key of ['ArrowUp', 'w']) keyActions.set(key, 6);
  for (const key of ['ArrowDown', 's']) keyActions.set(key, 5);
}

function start(engine) {
  if (engine._vp_init() !== 0) throw new Error('作品无法初始化。');
  const width = engine._vp_width();
  const height = engine._vp_height();
  const rate = engine._vp_tick_hz();
  const tickDuration = 1000 / rate;
  const context = screen.getContext('2d', { alpha: false });
  if (!context) throw new Error('浏览器无法创建绘图画布。');
  screen.width = width;
  screen.height = height;
  const image = context.createImageData(width, height);
  const keys = new Set();
  const pointers = new Map();
  let paused = false;
  let previous = performance.now();
  let elapsed = 0;
  let sampled = -Infinity;

  function render() {
    const address = engine._vp_render();
    if (!address) throw new Error('模拟器未返回画面。');
    const pixels = engine.HEAPU16.subarray(address / 2, address / 2 + width * height);
    for (let i = 0, offset = 0; i < pixels.length; i++, offset += 4) {
      const rgb = pixels[i];
      const red = rgb >> 11;
      const green = (rgb >> 5) & 63;
      const blue = rgb & 31;
      image.data[offset] = (red << 3) | (red >> 2);
      image.data[offset + 1] = (green << 2) | (green >> 4);
      image.data[offset + 2] = (blue << 3) | (blue >> 2);
      image.data[offset + 3] = 255;
    }
    context.putImageData(image, 0, 0);
  }

  function refreshState() {
    const address = engine._vp_state();
    if (!address) return;
    const data = JSON.parse(engine.UTF8ToString(address));
    state.textContent = JSON.stringify(data, null, 2);
    const text = `${width} × ${height} · ${rate} Hz`;
    if (stats.textContent !== text) stats.textContent = text;
  }

  function setAction(action, pressed) {
    engine._vp_input(1, action, 0, 0, 0, pressed);
  }

  function key(event) {
    const value = event.key.length === 1 ? event.key.toLowerCase() : event.key;
    const action = keyActions.get(value);
    if (action === undefined) return;
    const pressed = event.type === 'keydown';
    if (pressed && document.activeElement !== screen) return;
    const held = keys.has(value);
    if (!pressed && !held) return;
    event.preventDefault();
    if (event.repeat || pressed === held) return;
    if (pressed) keys.add(value);
    else keys.delete(value);
    const active = [...keys].some(item => keyActions.get(item) === action);
    setAction(action, active);
  }

  function pointer(event) {
    const id = event.pointerId;
    if (event.type === 'pointerdown') {
      screen.focus({ preventScroll: true });
      screen.setPointerCapture(id);
    } else if (!pointers.has(id)) return;
    const bounds = screen.getBoundingClientRect();
    const x = Math.max(0, Math.min(width - 1, (event.clientX - bounds.left) * width / bounds.width));
    const y = Math.max(0, Math.min(height - 1, (event.clientY - bounds.top) * height / bounds.height));
    const active = event.type === 'pointerdown' || event.type === 'pointermove';
    if (active) pointers.set(id, [x, y]);
    else pointers.delete(id);
    engine._vp_input(2, 0, x, y, id, active);
    event.preventDefault();
  }

  function release() {
    for (const action of new Set([...keys].map(key => keyActions.get(key)))) setAction(action, false);
    for (const [id, [x, y]] of pointers) engine._vp_input(2, 0, x, y, id, false);
    keys.clear();
    pointers.clear();
  }

  function frame(now) {
    if (!paused) {
      elapsed += Math.min(now - previous, 4 * tickDuration);
      if (elapsed >= tickDuration) {
        while (elapsed >= tickDuration) {
          engine._vp_update();
          elapsed -= tickDuration;
        }
        render();
      }
    }
    if (now - sampled >= 250) {
      refreshState();
      sampled = now;
    }
    previous = now;
    requestAnimationFrame(frame);
  }

  for (const name of ['pointerdown', 'pointermove', 'pointerup', 'pointercancel', 'lostpointercapture']) {
    screen.addEventListener(name, pointer);
  }
  window.addEventListener('keydown', key);
  window.addEventListener('keyup', key);
  window.addEventListener('blur', release);
  pause.addEventListener('click', () => {
    paused = !paused;
    elapsed = 0;
    pause.textContent = paused ? '继续出帧' : '暂停帧';
    step.disabled = !paused;
  });
  step.addEventListener('click', () => {
    engine._vp_update();
    render();
    refreshState();
  });
  reset.addEventListener('click', () => {
    release();
    engine._vp_input(3, 3, 0, 0, 0, 1);
    render();
    refreshState();
  });
  render();
  refreshState();
  pause.disabled = reset.disabled = false;
  requestAnimationFrame(frame);
}

try {
  start(await createVibeGame());
} catch (error) {
  stats.dataset.error = 'true';
  stats.textContent = '模拟器加载失败。请刷新页面。';
  console.error(error);
}
