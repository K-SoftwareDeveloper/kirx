// Orbit the original glass prism without changing the artwork.
(() => {
  const hero = document.querySelector('.hero');
  const prism = hero.querySelector('.prism');
  const sky = hero.querySelector('.sky');
  const ctx = sky.getContext('2d');
  if (!ctx) return;

  const button = hero.querySelector('.motion-toggle');
  const reduced = matchMedia('(prefers-reduced-motion: reduce)');
  const ja = document.documentElement.lang === 'ja';
  let paused = reduced.matches, visible = false;
  let x, y, radius, stars, light;
  let time = 0, last = 0, frame = 0;
  let driftX = 0, driftY = 0, aimX = 0, aimY = 0;

  // All distances in the scene are relative to the width of the artwork.
  const rings = [
    { size: .56, tilt: -.43, depth: .36, speed: .33, color: '#70ceff' },
    { size: .59, tilt: -.46, depth: .38, speed: .19, color: '#a68cff' },
    { size: .66, tilt: -.31, depth: .40, speed: -.21, color: '#a886ff' },
    { size: .52, tilt: .74, depth: .57, speed: .15, color: '#92a8ff' }
  ];
  function draw() {
    ctx.clearRect(0, 0, sky.clientWidth, sky.clientHeight);
    ctx.save();
    ctx.translate(x, y);
    ctx.globalCompositeOperation = light ? 'source-over' : 'lighter';
    for (const star of stars) {
      const px = star.x + driftX * star.z * 14;
      const py = star.y + driftY * star.z * 12;
      ctx.globalAlpha = (.54 + .32 * Math.sin(star.phase + time * star.z)) * star.z;
      ctx.fillStyle = light ? '#544ac4' : '#c9deff';
      const r = star.z * 1.3;
      ctx.fillRect(px - r / 2, py - r / 2, r, r);
      if (star.z > .95) {
        ctx.fillRect(px - .5, py - 3, 1, 6);
        ctx.fillRect(px - 3, py - .5, 6, 1);
      }
    }
    for (const [index, ring] of rings.entries()) {
      const a = radius * ring.size;
      const b = a * (ring.depth + .06 * driftY + .025 * Math.sin(time * .4 + index));
      ctx.save();
      ctx.rotate(ring.tilt + .11 * driftX + .06 * Math.sin(time * .26 + index));
      const angle = time * ring.speed + index * 2.18 + .32;
      ctx.beginPath();
      ctx.ellipse(0, 0, a, b, 0, 0, Math.PI * 2);
      ctx.globalAlpha = index === 0 ? .42 : .19;
      ctx.strokeStyle = light ? '#5046a7' : ring.color;
      ctx.lineWidth = .85;
      ctx.stroke();

      // Taper the light trail along the ellipse, not along the screen axes.
      const step = Math.sign(ring.speed) * .016;
      ctx.lineWidth = 1.35;
      for (let i = 0; i < 28; i++) {
        const t = angle - step * i;
        ctx.beginPath();
        ctx.moveTo(a * Math.cos(t), b * Math.sin(t));
        ctx.lineTo(a * Math.cos(t - step), b * Math.sin(t - step));
        ctx.globalAlpha = .8 * (1 - i / 28) ** 2;
        ctx.stroke();
      }
      ctx.translate(a * Math.cos(angle), b * Math.sin(angle));
      ctx.globalAlpha = .95;
      const flare = ctx.createRadialGradient(0, 0, 0, 0, 0, 18);
      flare.addColorStop(0, light ? '#493fc5' : '#fff');
      flare.addColorStop(.08, ring.color);
      flare.addColorStop(.28, ring.color + '66');
      flare.addColorStop(1, ring.color + '00');
      ctx.fillStyle = flare;
      ctx.fillRect(-18, -18, 36, 36);
      ctx.restore();
    }
    ctx.restore();
  }

  function resize() {
    const rect = prism.getBoundingClientRect();
    const bounds = hero.getBoundingClientRect();
    x = rect.left + rect.width / 2 - bounds.left;
    y = rect.top + rect.height / 2 - bounds.top;
    radius = rect.width;
    const dpi = Math.min(devicePixelRatio, 1.5);
    sky.width = Math.round(bounds.width * dpi);
    sky.height = Math.round(bounds.height * dpi);
    ctx.setTransform(dpi, 0, 0, dpi, 0, 0);
    // Reuse the same star positions between frames; limit the cost on wide displays.
    stars = Array.from({ length: Math.min(540, Math.ceil(radius * .8)) }, () => ({
      x: (Math.random() - .5) * radius * 1.9, y: (Math.random() - .5) * radius * 1.15,
      z: .32 + .68 * Math.random(), phase: Math.random() * Math.PI * 2
    }));
    draw();
  }

  function tick(now) {
    frame = requestAnimationFrame(tick);
    if (now - last < 32) return;
    time += Math.min(65, now - last) / 1000;
    last = now;
    driftX += (aimX - driftX) * .09;
    driftY += (aimY - driftY) * .09;
    draw();
  }
  function sync() {
    cancelAnimationFrame(frame);
    if (visible && !paused && !document.hidden) frame = requestAnimationFrame(tick);
    button.dataset.paused = String(paused);
    button.title = paused ? (ja ? '星の動きを再開' : 'Play animation')
                          : (ja ? '星の動きを止める' : 'Pause animation');
    button.setAttribute('aria-label', button.title);
  }
  button.hidden = false;
  button.addEventListener('click', () => { paused = !paused; sync(); });
  hero.addEventListener('pointermove', event => {
    if (paused) return;
    const rect = prism.getBoundingClientRect();
    const norm = value => Math.max(-1, Math.min(1, value * 2 - 1));
    aimX = norm((event.clientX - rect.left) / rect.width);
    aimY = norm((event.clientY - rect.top) / rect.height);
  });
  hero.addEventListener('pointerleave', () => { aimX = aimY = 0; });
  reduced.addEventListener('change', () => { paused = reduced.matches; sync(); });
  document.addEventListener('visibilitychange', sync);
  const theme = () => { light = document.documentElement.dataset.theme === 'light'; };
  theme();
  new MutationObserver(() => { theme(); draw(); })
    .observe(document.documentElement, { attributeFilter: ['data-theme'] });
  const size = new ResizeObserver(resize);
  size.observe(prism);
  size.observe(hero);
  resize();
  sync();
  new IntersectionObserver(([entry]) => { visible = entry.isIntersecting; sync(); }).observe(hero);
})();
