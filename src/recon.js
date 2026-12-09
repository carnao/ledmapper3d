// ===== Ricostruzione 3D (SfM con corrispondenze note = indice LED) =====
// Convenzioni: pixel u→destra, v→giù, centrati sul centro immagine. Camera: Xc = R·X + t, z avanti.
const RC = (() => {
  const dot = (a, b) => a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
  const cross = (a, b) => [a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]];
  const nrm = a => Math.hypot(a[0], a[1], a[2]);
  const scl = (a, s) => [a[0] * s, a[1] * s, a[2] * s];
  const add = (a, b) => [a[0] + b[0], a[1] + b[1], a[2] + b[2]];
  const sub = (a, b) => [a[0] - b[0], a[1] - b[1], a[2] - b[2]];
  const mv = (M, v) => [dot(M[0], v), dot(M[1], v), dot(M[2], v)];
  const T3 = M => [[M[0][0], M[1][0], M[2][0]], [M[0][1], M[1][1], M[2][1]], [M[0][2], M[1][2], M[2][2]]];
  const mm = (A, B) => A.map(r => [0, 1, 2].map(j => r[0] * B[0][j] + r[1] * B[1][j] + r[2] * B[2][j]));
  const det3 = M => dot(M[0], cross(M[1], M[2]));
  const I3 = () => [[1, 0, 0], [0, 1, 0], [0, 0, 1]];

  function eig(A) { // Jacobi, simmetrica
    const n = A.length, a = A.map(r => r.slice());
    const V = [...Array(n)].map((_, i) => { const r = new Array(n).fill(0); r[i] = 1; return r; });
    for (let sw = 0; sw < 60; sw++) {
      let off = 0, tot = 0;
      for (let i = 0; i < n; i++) for (let j = 0; j < n; j++) { const q = a[i][j] * a[i][j]; tot += q; if (i !== j) off += q; }
      if (off <= 1e-28 * tot || off === 0) break;
      for (let p = 0; p < n; p++) for (let q = p + 1; q < n; q++) {
        const apq = a[p][q]; if (apq === 0) continue;
        const th = (a[q][q] - a[p][p]) / (2 * apq);
        const t = (th >= 0 ? 1 : -1) / (Math.abs(th) + Math.sqrt(th * th + 1));
        const c = 1 / Math.sqrt(t * t + 1), s = t * c;
        for (let k = 0; k < n; k++) { const x = a[k][p], y = a[k][q]; a[k][p] = c * x - s * y; a[k][q] = s * x + c * y; }
        for (let k = 0; k < n; k++) { const x = a[p][k], y = a[q][k]; a[p][k] = c * x - s * y; a[q][k] = s * x + c * y; }
        for (let k = 0; k < n; k++) { const x = V[k][p], y = V[k][q]; V[k][p] = c * x - s * y; V[k][q] = s * x + c * y; }
      }
    }
    return { vals: a.map((r, i) => r[i]), V };
  }
  function nullVec(rows) { // vettore che minimizza |A x|
    const n = rows[0].length, A = [...Array(n)].map(() => new Array(n).fill(0));
    for (const r of rows) for (let i = 0; i < n; i++) { const ri = r[i]; if (ri) for (let j = i; j < n; j++) A[i][j] += ri * r[j]; }
    for (let i = 0; i < n; i++) for (let j = 0; j < i; j++) A[i][j] = A[j][i];
    const { vals, V } = eig(A); let k = 0;
    for (let i = 1; i < n; i++) if (vals[i] < vals[k]) k = i;
    return V.map(r => r[k]);
  }
  function svd3(M) {
    const { vals, V } = eig(mm(T3(M), M));
    const o = [0, 1, 2].sort((a, b) => vals[b] - vals[a]);
    const v = o.map(k => [V[0][k], V[1][k], V[2][k]]);
    const s = o.map(k => Math.sqrt(Math.max(vals[k], 0)));
    let u1 = mv(M, v[0]); u1 = scl(u1, 1 / (nrm(u1) || 1));
    let u2 = mv(M, v[1]); u2 = sub(u2, scl(u1, dot(u1, u2))); u2 = scl(u2, 1 / (nrm(u2) || 1));
    let u3 = cross(u1, u2);
    if (s[2] > 1e-9 * s[0] && dot(u3, mv(M, v[2])) < 0) u3 = scl(u3, -1);
    return { U: T3([u1, u2, u3]), S: s, V: T3(v) };
  }
  function expSO3(w) {
    const th = nrm(w);
    if (th < 1e-12) return [[1, -w[2], w[1]], [w[2], 1, -w[0]], [-w[1], w[0], 1]];
    const k = scl(w, 1 / th), s = Math.sin(th), c = 1 - Math.cos(th);
    const K = [[0, -k[2], k[1]], [k[2], 0, -k[0]], [-k[1], k[0], 0]], K2 = mm(K, K);
    return [0, 1, 2].map(i => [0, 1, 2].map(j => (i === j ? 1 : 0) + s * K[i][j] + c * K2[i][j]));
  }
  function solve(A, b, n) { // Gauss con pivot, A piatta n×n (distrutta)
    const x = Float64Array.from(b);
    for (let c = 0; c < n; c++) {
      let p = c, m = Math.abs(A[c * n + c]);
      for (let r = c + 1; r < n; r++) { const v = Math.abs(A[r * n + c]); if (v > m) { m = v; p = r; } }
      if (m < 1e-300) continue;
      if (p !== c) { for (let k = 0; k < n; k++) { const t = A[c * n + k]; A[c * n + k] = A[p * n + k]; A[p * n + k] = t; } const t = x[c]; x[c] = x[p]; x[p] = t; }
      const d = A[c * n + c];
      for (let r = c + 1; r < n; r++) {
        const f = A[r * n + c] / d; if (!f) continue;
        for (let k = c; k < n; k++) A[r * n + k] -= f * A[c * n + k];
        x[r] -= f * x[c];
      }
    }
    for (let c = n - 1; c >= 0; c--) {
      let s = x[c]; for (let k = c + 1; k < n; k++) s -= A[c * n + k] * x[k];
      const d = A[c * n + c]; x[c] = Math.abs(d) < 1e-300 ? 0 : s / d;
    }
    return x;
  }
  function inv3(m) { // m piatta 9
    const [a, b, c, d, e, f, g, h, i] = m, A = e * i - f * h, B = -(d * i - f * g), C = d * h - e * g;
    const D = a * A + b * B + c * C; if (Math.abs(D) < 1e-300) return null; const r = 1 / D;
    return [A * r, -(b * i - c * h) * r, (b * f - c * e) * r, B * r, (a * i - c * g) * r, -(a * f - c * d) * r, C * r, -(a * h - b * g) * r, (a * e - b * d) * r];
  }

  // ----- geometria -----
  function triangulate(list) { // list: [{R,t,x,y}] coord normalizzate
    const rows = [];
    for (const o of list) {
      const { R, t, x, y } = o;
      rows.push([x * R[2][0] - R[0][0], x * R[2][1] - R[0][1], x * R[2][2] - R[0][2], x * t[2] - t[0]]);
      rows.push([y * R[2][0] - R[1][0], y * R[2][1] - R[1][1], y * R[2][2] - R[1][2], y * t[2] - t[1]]);
    }
    const h = nullVec(rows);
    if (Math.abs(h[3]) < 1e-12) return null;
    return [h[0] / h[3], h[1] / h[3], h[2] / h[3]];
  }
  const center = c => scl(mv(T3(c.R), c.t), -1);
  function rayAngle(X, cams) { // angolo massimo fra raggi (gradi)
    let best = 0;
    for (let i = 0; i < cams.length; i++) for (let j = i + 1; j < cams.length; j++) {
      const a = sub(center(cams[i]), X), b = sub(center(cams[j]), X);
      const c = dot(a, b) / (nrm(a) * nrm(b) || 1); best = Math.max(best, Math.acos(Math.min(1, Math.max(-1, c))));
    }
    return best * 180 / Math.PI;
  }
  function essential(pairs) {
    const rows = pairs.map(([x1, y1, x2, y2]) => [x2 * x1, x2 * y1, x2, y2 * x1, y2 * y1, y2, x1, y1, 1]);
    const e = nullVec(rows);
    const E = [[e[0], e[1], e[2]], [e[3], e[4], e[5]], [e[6], e[7], e[8]]];
    const { U, V } = svd3(E);
    return mm(mm(U, [[1, 0, 0], [0, 1, 0], [0, 0, 0]]), T3(V));
  }
  function sampson(E, p) {
    const a = [p[0], p[1], 1], b = [p[2], p[3], 1];
    const Ea = mv(E, a), Etb = mv(T3(E), b), n = dot(b, Ea);
    return n * n / (Ea[0] * Ea[0] + Ea[1] * Ea[1] + Etb[0] * Etb[0] + Etb[1] * Etb[1] + 1e-30);
  }
  function rng(seed) { let s = seed >>> 0 || 1; return () => { s ^= s << 13; s >>>= 0; s ^= s >> 17; s ^= s << 5; s >>>= 0; return s / 4294967296; }; }
  function sample(n, k, rnd) { const s = new Set(); while (s.size < k) s.add(Math.floor(rnd() * n)); return [...s]; }

  function relPose(pairs, thr, rnd) {
    if (pairs.length < 8) return null;
    let best = null, bestN = 0;
    for (let it = 0; it < 400; it++) {
      const E = essential(sample(pairs.length, 8, rnd).map(i => pairs[i]));
      let n = 0; for (const p of pairs) if (sampson(E, p) < thr) n++;
      if (n > bestN) { bestN = n; best = E; }
    }
    if (!best) return null;
    let inl = pairs.map((p, i) => sampson(best, p) < thr ? i : -1).filter(i => i >= 0);
    if (inl.length >= 8) {
      const E2 = essential(inl.map(i => pairs[i]));
      const inl2 = pairs.map((p, i) => sampson(E2, p) < thr ? i : -1).filter(i => i >= 0);
      if (inl2.length >= inl.length) { best = E2; inl = inl2; }
    }
    let { U, V } = svd3(best);
    if (det3(U) < 0) U = scl3(U, -1);
    if (det3(V) < 0) V = scl3(V, -1);
    const W = [[0, -1, 0], [1, 0, 0], [0, 0, 1]];
    const Rs = [mm(mm(U, W), T3(V)), mm(mm(U, T3(W)), T3(V))];
    const u3 = [U[0][2], U[1][2], U[2][2]];
    let sel = null, selN = -1;
    const c0 = { R: I3(), t: [0, 0, 0] };
    for (const R of Rs) for (const t of [u3, scl(u3, -1)]) {
      const c1 = { R, t }; let n = 0;
      for (const i of inl) {
        const p = pairs[i];
        const X = triangulate([{ ...c0, x: p[0], y: p[1] }, { ...c1, x: p[2], y: p[3] }]);
        if (X && X[2] > 0 && mv(R, X)[2] + t[2] > 0) n++;
      }
      if (n > selN) { selN = n; sel = c1; }
    }
    return { cam: sel, inliers: inl, nFront: selN };
  }
  const scl3 = (M, s) => M.map(r => r.map(v => v * s));

  function pnp(X3, xy, f, thrPx, rnd, seeds) {
    const n = X3.length; if (n < 6) return null;
    const dlt = idx => {
      let c = [0, 0, 0]; for (const i of idx) c = add(c, X3[i]); c = scl(c, 1 / idx.length);
      let s = 0; for (const i of idx) s += nrm(sub(X3[i], c)); s = s / idx.length || 1;
      const rows = [];
      for (const i of idx) {
        const P = scl(sub(X3[i], c), 1 / s), [x, y] = xy[i];
        rows.push([P[0], P[1], P[2], 1, 0, 0, 0, 0, -x * P[0], -x * P[1], -x * P[2], -x]);
        rows.push([0, 0, 0, 0, P[0], P[1], P[2], 1, -y * P[0], -y * P[1], -y * P[2], -y]);
      }
      const h = nullVec(rows);
      let M = [[h[0], h[1], h[2]], [h[4], h[5], h[6]], [h[8], h[9], h[10]]].map(r => r.map(v => v / s));
      let p4 = [h[3], h[7], h[11]]; p4 = sub(p4, mv(M, c));
      if (det3(M) < 0) { M = scl3(M, -1); p4 = scl(p4, -1); }
      const { U, S, V } = svd3(M);
      let R = mm(U, T3(V)); if (det3(R) < 0) return null;
      const k = (S[0] + S[1] + S[2]) / 3; if (!(k > 0)) return null;
      return { R, t: scl(p4, 1 / k) };
    };
    const err = (cam, i) => {
      const Xc = add(mv(cam.R, X3[i]), cam.t); if (Xc[2] <= 0) return 1e9;
      return f * Math.hypot(Xc[0] / Xc[2] - xy[i][0], Xc[1] / Xc[2] - xy[i][1]);
    };
    let best = null, bestN = 0;
    for (let it = 0; it < 300; it++) {
      const cam = dlt(sample(n, 6, rnd)); if (!cam) continue;
      let k = 0; for (let i = 0; i < n; i++) if (err(cam, i) < thrPx) k++;
      if (k > bestN) { bestN = k; best = cam; }
    }
    const all = [...Array(n).keys()];
    for (const sd of seeds || []) {
      const cam = refinePose(sd, X3, xy, f, all, thrPx);
      const k = all.filter(i => err(cam, i) < thrPx).length;
      if (k > bestN) { bestN = k; best = cam; }
    }
    if (!best || bestN < 6) return null;
    for (let r = 0; r < 3; r++) {
      const inl2 = [...Array(n).keys()].filter(i => err(best, i) < thrPx * (r ? 1 : 2));
      if (inl2.length < 6) break;
      const ref = refinePose(best, X3, xy, f, inl2, thrPx / 2);
      const k = [...Array(n).keys()].filter(i => err(ref, i) < thrPx).length;
      if (k >= bestN) { best = ref; bestN = k; }
    }
    return { cam: best, n: bestN };
  }

  function refinePose(cam, X3, xy, f, idx, huber) {
    let c = { R: cam.R, t: cam.t };
    const cost = cc => { let s = 0; for (const i of idx) { const Xc = add(mv(cc.R, X3[i]), cc.t); const e = Xc[2] > 1e-9 ? f * Math.hypot(Xc[0] / Xc[2] - xy[i][0], Xc[1] / Xc[2] - xy[i][1]) : 1e4; s += e <= huber ? e * e / 2 : huber * (e - huber / 2); } return s; };
    let cur = cost(c), lam = 1e-3;
    for (let it = 0; it < 25; it++) {
      const H = new Float64Array(36), g = new Float64Array(6);
      for (const i of idx) {
        const RX = mv(c.R, X3[i]), Xc = add(RX, c.t); if (Xc[2] <= 1e-9) continue;
        const iz = 1 / Xc[2], px = Xc[0] * iz, py = Xc[1] * iz;
        const r = [f * (px - xy[i][0]), f * (py - xy[i][1])], e = Math.hypot(r[0], r[1]), w = e <= huber ? 1 : huber / e;
        const D = [[f * iz, 0, -f * px * iz], [0, f * iz, -f * py * iz]];
        const Sk = [[0, RX[2], -RX[1]], [-RX[2], 0, RX[0]], [RX[1], -RX[0], 0]];
        const J = [0, 1].map(a => [...[0, 1, 2].map(k => D[a][0] * Sk[0][k] + D[a][1] * Sk[1][k] + D[a][2] * Sk[2][k]), ...D[a]]);
        for (let a = 0; a < 6; a++) { g[a] -= w * (J[0][a] * r[0] + J[1][a] * r[1]); for (let b = 0; b < 6; b++) H[a * 6 + b] += w * (J[0][a] * J[0][b] + J[1][a] * J[1][b]); }
      }
      let ok = false;
      for (let tr = 0; tr < 8; tr++) {
        const A = Float64Array.from(H); for (let a = 0; a < 6; a++) A[a * 7] = H[a * 7] * (1 + lam) + 1e-12;
        const d = solve(A, g, 6);
        const nc = { R: mm(expSO3([d[0], d[1], d[2]]), c.R), t: add(c.t, [d[3], d[4], d[5]]) };
        const nCost = cost(nc);
        if (nCost < cur) { const rel = (cur - nCost) / (cur || 1); c = nc; cur = nCost; lam = Math.max(lam / 3, 1e-9); ok = true; if (rel < 1e-8) it = 99; break; }
        lam *= 6;
      }
      if (!ok) break;
    }
    return c;
  }

  // ----- bundle adjustment (LM + complemento di Schur, Huber) -----
  function bundle(st, opt) {
    const { cams, X, obs } = st; const huber = opt.huber || 3, refineF = !!opt.refineF;
    const varOf = new Map(); let nc = refineF ? 1 : 0;
    cams.forEach((c, i) => { if (c && i !== st.ref) { varOf.set(i, nc); nc += 6; } });
    const pts = []; for (let j = 0; j < X.length; j++) if (X[j] && obs[j].filter(o => cams[o.v]).length >= 2) pts.push(j);
    const evalCost = (f, C, P) => {
      let s = 0;
      for (const j of pts) for (const o of obs[j]) {
        const c = C[o.v]; if (!c) continue;
        const Xc = add(mv(c.R, P[j]), c.t);
        let e = Xc[2] > 1e-9 ? Math.hypot(f * Xc[0] / Xc[2] - o.u, f * Xc[1] / Xc[2] - o.w) : 1e4;
        s += e <= huber ? e * e / 2 : huber * (e - huber / 2);
      }
      return s;
    };
    let cost = evalCost(st.f, cams, X), lambda = 1e-3;
    for (let iter = 0; iter < (opt.iters || 30); iter++) {
      const U = new Float64Array(nc * nc), g = new Float64Array(nc), blocks = [];
      for (const j of pts) {
        const Vj = new Float64Array(9), gp = new Float64Array(3), W = new Map();
        for (const o of obs[j]) {
          const c = cams[o.v]; if (!c) continue;
          const RX = mv(c.R, X[j]), Xc = add(RX, c.t); if (Xc[2] <= 1e-9) continue;
          const iz = 1 / Xc[2], f = st.f, px = Xc[0] * iz, py = Xc[1] * iz;
          const r = [f * px - o.u, f * py - o.w], e = Math.hypot(r[0], r[1]), wgt = e <= huber ? 1 : huber / e;
          const D = [[f * iz, 0, -f * px * iz], [0, f * iz, -f * py * iz]];
          const JX = D.map(row => [0, 1, 2].map(k => row[0] * c.R[0][k] + row[1] * c.R[1][k] + row[2] * c.R[2][k]));
          const Sk = [[0, RX[2], -RX[1]], [-RX[2], 0, RX[0]], [RX[1], -RX[0], 0]]; // -[RX]x
          const Jw = D.map(row => [0, 1, 2].map(k => row[0] * Sk[0][k] + row[1] * Sk[1][k] + row[2] * Sk[2][k]));
          const cols = [], idx = [];
          if (refineF) { idx.push(0); cols.push([px, py]); }
          const b = varOf.get(o.v);
          if (b !== undefined) for (let k = 0; k < 3; k++) { idx.push(b + k); cols.push([Jw[0][k], Jw[1][k]]); }
          if (b !== undefined) for (let k = 0; k < 3; k++) { idx.push(b + 3 + k); cols.push([D[0][k], D[1][k]]); }
          for (let a = 0; a < idx.length; a++) {
            const ca = cols[a];
            g[idx[a]] -= wgt * (ca[0] * r[0] + ca[1] * r[1]);
            for (let q = 0; q < idx.length; q++) U[idx[a] * nc + idx[q]] += wgt * (ca[0] * cols[q][0] + ca[1] * cols[q][1]);
            let wr = W.get(idx[a]); if (!wr) { wr = [0, 0, 0]; W.set(idx[a], wr); }
            for (let k = 0; k < 3; k++) wr[k] += wgt * (ca[0] * JX[0][k] + ca[1] * JX[1][k]);
          }
          for (let a = 0; a < 3; a++) {
            gp[a] -= wgt * (JX[0][a] * r[0] + JX[1][a] * r[1]);
            for (let q = 0; q < 3; q++) Vj[a * 3 + q] += wgt * (JX[0][a] * JX[0][q] + JX[1][a] * JX[1][q]);
          }
        }
        blocks.push({ j, Vj, gp, W: [...W.entries()] });
      }
      let improved = false;
      for (let tries = 0; tries < 8; tries++) {
        const S = Float64Array.from(U), rhs = Float64Array.from(g);
        for (let a = 0; a < nc; a++) S[a * nc + a] = U[a * nc + a] * (1 + lambda) + 1e-9;
        for (const B of blocks) {
          const Vd = Array.from(B.Vj); for (let a = 0; a < 3; a++) Vd[a * 4] = B.Vj[a * 4] * (1 + lambda) + 1e-12;
          B.Vi = inv3(Vd);
          if (!B.Vi) continue;
          const WVi = B.W.map(([i, w]) => [i, [0, 1, 2].map(k => w[0] * B.Vi[k] + w[1] * B.Vi[3 + k] + w[2] * B.Vi[6 + k])]);
          for (const [i, wv] of WVi) {
            rhs[i] -= wv[0] * B.gp[0] + wv[1] * B.gp[1] + wv[2] * B.gp[2];
            for (const [q, w2] of B.W) S[i * nc + q] -= wv[0] * w2[0] + wv[1] * w2[1] + wv[2] * w2[2];
          }
        }
        const dc = nc ? solve(S, rhs, nc) : new Float64Array(0);
        const nf = refineF ? st.f + dc[0] : st.f;
        const nC = cams.map((c, i) => {
          if (!c) return c; const b = varOf.get(i); if (b === undefined) return c;
          return { R: mm(expSO3([dc[b], dc[b + 1], dc[b + 2]]), c.R), t: add(c.t, [dc[b + 3], dc[b + 4], dc[b + 5]]) };
        });
        const nX = X.slice();
        for (const B of blocks) {
          if (!B.Vi) continue;
          const r = Array.from(B.gp);
          for (const [i, w] of B.W) for (let k = 0; k < 3; k++) r[k] -= w[k] * dc[i];
          nX[B.j] = add(X[B.j], [0, 1, 2].map(k => B.Vi[k * 3] * r[0] + B.Vi[k * 3 + 1] * r[1] + B.Vi[k * 3 + 2] * r[2]));
        }
        const nCost = nf > 10 ? evalCost(nf, nC, nX) : Infinity;
        if (nCost < cost) {
          const rel = (cost - nCost) / (cost || 1);
          st.f = nf; nC.forEach((c, i) => cams[i] = c); nX.forEach((p, i) => X[i] = p);
          cost = nCost; lambda = Math.max(lambda / 3, 1e-9); improved = true;
          if (rel < 1e-7) iter = 1e9;
          break;
        }
        lambda *= 6;
      }
      if (!improved) break;
    }
    return cost;
  }

  function reprojErr(st, j, o) {
    const c = st.cams[o.v]; const Xc = add(mv(c.R, st.X[j]), c.t);
    if (Xc[2] <= 1e-9) return 1e9;
    return Math.hypot(st.f * Xc[0] / Xc[2] - o.u, st.f * Xc[1] / Xc[2] - o.w);
  }

  const rot = (ax, d) => { const w = [0, 0, 0]; w[ax] = d * Math.PI / 180; return expSO3(w); };
  const GUESSES = [];
  for (const th of [10, 20, 35, 50, 70, 90]) { GUESSES.push([th, 0], [-th, 0]); }
  for (const ph of [15, 30]) { GUESSES.push([0, ph], [0, -ph]); }
  function guessCam(th, ph) { // vista b che guarda lo stesso punto (profondità 1) ruotando attorno a esso
    const Q = mm(rot(1, th), rot(0, ph)), T = [0, 0, 1];
    const C = sub(T, [Q[0][2], Q[1][2], Q[2][2]]);
    const R = T3(Q); return { R, t: scl(mv(R, C), -1) };
  }
  function evalPair(pairs, f, cam, thr, iters) {
    const n = pairs.length, c0 = { R: I3(), t: [0, 0, 0] };
    const X = pairs.map(p => triangulate([{ ...c0, x: p[0], y: p[1] }, { ...cam, x: p[2], y: p[3] }]));
    const obs = pairs.map(p => [{ v: 0, u: p[0] * f, w: p[1] * f }, { v: 1, u: p[2] * f, w: p[3] * f }]);
    const st = { f, cams: [c0, { R: cam.R, t: cam.t }], X: X.map(x => x && x[2] > 0 ? x : [0, 0, 1]), obs, ref: 0 };
    bundle(st, { iters, huber: thr / 2 });
    let k = 0, cost = 0; const angs = [];
    for (let j = 0; j < n; j++) {
      const e = Math.max(reprojErr(st, j, obs[j][0]), reprojErr(st, j, obs[j][1]));
      if (e < thr) { k++; cost += e; angs.push(rayAngle(st.X[j], st.cams)); }
    }
    angs.sort((x, y) => x - y);
    const t = st.cams[1].t, tn = nrm(t);
    if (!(tn > 0)) return null;
    return { n: k, cost, med: angs[angs.length >> 1] || 0, cam: st.cams[1] };
  }

  // ----- pipeline -----
  // views: [{w,h,pts:[[u,v]|null,...]}], nLeds, opts {fovDeg, refineF, log}
  function reconstruct(views, nLeds, opts = {}) {
    const log = opts.log || (() => {}), rnd = rng(12345);
    const W0 = Math.max(views[0].w, views[0].h);
    const f0 = (W0 / 2) / Math.tan((opts.fovDeg || 66) * Math.PI / 360);
    const obs = [...Array(nLeds)].map(() => []);
    views.forEach((vw, vi) => {
      const s = W0 / Math.max(vw.w, vw.h) / (vw.zoom || 1);
      vw.pts.forEach((p, j) => { if (p && j < nLeds) obs[j].push({ v: vi, u: (p[0] - vw.w / 2) * s, w: (p[1] - vw.h / 2) * s }); });
    });
    const st = { f: f0, cams: views.map(() => null), X: new Array(nLeds).fill(null), obs, ref: -1 };
    const nv = views.length; if (nv < 2) throw new Error('Servono almeno 2 viste');
    // coppia iniziale
    let best = null;
    const plist = [];
    for (let a = 0; a < nv; a++) for (let b = a + 1; b < nv; b++) {
      const pairs = [];
      for (let j = 0; j < nLeds; j++) {
        const oa = obs[j].find(o => o.v === a), ob = obs[j].find(o => o.v === b);
        if (oa && ob) pairs.push([oa.u / f0, oa.w / f0, ob.u / f0, ob.w / f0]);
      }
      if (pairs.length >= 12) plist.push({ a, b, pairs });
    }
    plist.sort((x, y) => y.pairs.length - x.pairs.length);
    const top = plist.length ? plist[0].pairs.length : 0;
    for (const { a, b, pairs } of plist.filter(p => p.pairs.length >= top * 0.4).slice(0, 8)) {
      const rp = relPose(pairs, Math.pow(4 / f0, 2), rnd);
      const cands = rp ? [rp.cam] : [];
      for (const [th, ph] of GUESSES) cands.push(guessCam(th, ph));
      const better = (ev, pb) => ev && (!pb || ev.n > pb.n || (ev.n === pb.n && ev.cost < pb.cost));
      const quick = cands.map(cam => evalPair(pairs, f0, cam, opts.thrPx || 6, 6)).filter(Boolean)
        .sort((x, y) => y.n - x.n || x.cost - y.cost).slice(0, 3);
      let pb = null;
      for (const q of quick) { const ev = evalPair(pairs, f0, q.cam, opts.thrPx || 6, 25); if (better(ev, pb)) pb = ev; }
      if (!pb) continue;
      const score = pb.n * Math.min(pb.med, 8);
      log(`Coppia ${a + 1}-${b + 1}: ${pairs.length} LED in comune, ${pb.n} coerenti, parallasse ${pb.med.toFixed(1)}°`);
      if (pb.med > 1.5 && (!best || score > best.score)) best = { a, b, cam: pb.cam, score };
    }
    if (!best) throw new Error('Nessuna coppia di viste con abbastanza LED in comune e angolo sufficiente (servono ≥12 LED comuni e viste spostate di almeno 10–20°).');
    st.ref = best.a; st.cams[best.a] = { R: I3(), t: [0, 0, 0] }; st.cams[best.b] = best.cam;
    log(`Partenza dalle viste ${best.a + 1} e ${best.b + 1}`);
    const thr = opts.thrPx || 6;
    const triAll = minAng => {
      let n = 0;
      for (let j = 0; j < nLeds; j++) {
        if (st.X[j]) continue;
        const os = obs[j].filter(o => st.cams[o.v]); if (os.length < 2) continue;
        const list = os.map(o => ({ ...st.cams[o.v], x: o.u / st.f, y: o.w / st.f }));
        const X = triangulate(list); if (!X) continue;
        const camsJ = os.map(o => st.cams[o.v]);
        if (rayAngle(X, camsJ) < minAng) continue;
        st.X[j] = X;
        if (os.some(o => reprojErr(st, j, o) > thr * 2)) { st.X[j] = null; continue; }
        n++;
      }
      return n;
    };
    triAll(1);
    bundle(st, { iters: 40 });
    const tried = new Set();
    for (;;) {
      let cand = -1, cn = 0;
      for (let v = 0; v < nv; v++) {
        if (st.cams[v] || tried.has(v)) continue;
        let n = 0; for (let j = 0; j < nLeds; j++) if (st.X[j] && obs[j].some(o => o.v === v)) n++;
        if (n > cn) { cn = n; cand = v; }
      }
      if (cand < 0 || cn < 8) break;
      const X3 = [], xy = [];
      for (let j = 0; j < nLeds; j++) {
        const o = st.X[j] && obs[j].find(o => o.v === cand);
        if (o) { X3.push(st.X[j]); xy.push([o.u / st.f, o.w / st.f]); }
      }
      let G = [0, 0, 0]; X3.forEach(p => G = add(G, p)); G = scl(G, 1 / X3.length);
      const seeds = [];
      st.cams.forEach(c => {
        if (!c) return;
        const Gc = add(mv(c.R, G), c.t);
        for (const [th, ph] of [[0, 0], ...GUESSES]) {
          const Q = mm(rot(1, th), rot(0, ph)), Cn = sub(Gc, mv(Q, Gc));
          seeds.push({ R: mm(T3(Q), c.R), t: mv(T3(Q), sub(c.t, Cn)) });
        }
      });
      const r = pnp(X3, xy, st.f, thr * 1.5, rnd, seeds);
      tried.add(cand);
      if (!r || r.n < 8) { log(`Vista ${cand + 1}: posizione non stimabile (${r ? r.n : 0} LED coerenti)`); continue; }
      if (r.n < cn * 0.4) { log(`Vista ${cand + 1} esclusa: solo ${r.n} LED su ${cn} sono coerenti con le altre viste. Probabilmente non inquadra gli stessi LED (un altro segmento?) o l'oggetto si è mosso.`); continue; }
      st.cams[cand] = r.cam; log(`Vista ${cand + 1} aggiunta (${r.n}/${cn} LED coerenti)`);
      bundle(st, { iters: 20 });
      triAll(1);
      bundle(st, { iters: 30 });
    }
    // pulizia outlier e rifinitura
    const nReg = st.cams.filter(Boolean).length;
    for (let pass = 0; pass < 2; pass++) {
      let removed = 0;
      for (let j = 0; j < nLeds; j++) {
        if (!st.X[j]) continue;
        const keep = obs[j].filter(o => !st.cams[o.v] || reprojErr(st, j, o) <= thr);
        removed += obs[j].length - keep.length; obs[j] = keep;
        if (keep.filter(o => st.cams[o.v]).length < 2) st.X[j] = null;
      }
      triAll(0.5);
      bundle(st, { iters: 50, refineF: opts.refineF !== false && nReg >= 3 });
      log(`Rifinitura ${pass + 1}: ${removed} osservazioni scartate, focale ${st.f.toFixed(0)} px`);
    }
    const excl = st.cams.map((c, i) => c ? -1 : i).filter(i => i >= 0);
    if (excl.length) log(`Viste non usate: ${excl.map(i => i + 1).join(', ')}.`);
    return finish(st, nLeds, opts);
  }

  function finish(st, nLeds, opts) {
    // orienta come la vista di riferimento (y su) e normalizza la scala
    const out = [];
    const flip = p => [p[0], -p[1], -p[2]];
    const R0 = st.cams[st.ref].R, t0 = st.cams[st.ref].t;
    const toRef = X => flip(add(mv(R0, X), t0));
    const P = st.X.map(X => X ? toRef(X) : null);
    const d = [];
    for (let j = 0; j + 1 < nLeds; j++) if (P[j] && P[j + 1]) d.push(nrm(sub(P[j], P[j + 1])));
    d.sort((a, b) => a - b);
    let s = d.length ? d[d.length >> 1] : 1; if (!(s > 0)) s = 1;
    let c = [0, 0, 0], n = 0; P.forEach(p => { if (p) { c = add(c, p); n++; } }); c = scl(c, 1 / (n || 1));
    const camC = st.cams.map(cm => cm ? toRef(center(cm)) : null);
    for (let j = 0; j < nLeds; j++) {
      if (!P[j]) { out.push(null); continue; }
      let nv = [0, 0, 0], err = 0, k = 0;
      for (const o of st.obs[j]) { if (!st.cams[o.v]) continue; nv = add(nv, scl(sub(camC[o.v], P[j]), 1 / (nrm(sub(camC[o.v], P[j])) || 1))); err += reprojErr(st, j, o); k++; }
      const nn = nrm(nv) || 1;
      out.push({ p: scl(sub(P[j], c), 1 / s), n: scl(nv, 1 / nn), err: k ? err / k : 0, views: k, interp: false });
    }
    const cams = camC.map(p => p ? scl(sub(p, c), 1 / s) : null);
    if (opts.interpolate !== false) interpolate(out, opts.breaks || []);
    return { leds: out, cams, f: st.f, found: out.filter(o => o && !o.interp).length };
  }

  function interpolate(out, breaks) { // breaks: primo LED di ogni segmento: non si interpola a cavallo
    const n = out.length; let i = 0;
    while (i < n) {
      if (out[i]) { i++; continue; }
      let a = i - 1, b = i; while (b < n && !out[b]) b++;
      if (a >= 0 && b < n && b - a <= 8 && !breaks.some(x => x > a && x <= b)) {
        for (let k = a + 1; k < b; k++) {
          const t = (k - a) / (b - a), A = out[a], B = out[b];
          const nn = add(scl(A.n, 1 - t), scl(B.n, t));
          out[k] = { p: add(scl(A.p, 1 - t), scl(B.p, t)), n: scl(nn, 1 / (nrm(nn) || 1)), err: 0, views: 0, interp: true };
        }
      }
      i = b;
    }
  }

  return { reconstruct, _t: { svd3, eig, expSO3, triangulate, mm, T3, det3 } };
})();
if (typeof module !== 'undefined') module.exports = RC;
