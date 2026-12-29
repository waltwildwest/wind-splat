// SPDX-License-Identifier: MIT
// Orthographic reference viewer for the isotropic pond splats. The water and
// lighting are part of the viewer. All fish positions, scales and pigments
// come from the decoded 32-byte records.
const stride = 8, bins = 8192;

export function renderer(canvas, count) {
  const keys = new Uint16Array(count), order = new Uint16Array(count);
  const histogram = new Uint32Array(bins);
  const device = canvas.getContext("webgl", {
    antialias: false, alpha: false, depth: false, powerPreference: "low-power"
  });
  const painter = device ? gpu(device) : software(canvas.getContext("2d"), count);
  let last;
  return (data, {yaw, pitch, roll, points, phase}) => {
    const scale = Math.min(2, window.devicePixelRatio || 1, 1550 / canvas.clientWidth,
                           device ? 2 : 730 / canvas.clientWidth);
    const width = Math.round(canvas.clientWidth * scale);
    const height = Math.round(canvas.clientHeight * scale);
    if (!width || !height) return;
    if (canvas.width !== width || canvas.height !== height) {
      canvas.width = width;
      canvas.height = height;
    }
    const px = Math.min(width * .38, height * .528);
    const f = new Float32Array(data.buffer, data.byteOffset, count * stride);
    const sy = Math.sin(yaw), cy = Math.cos(yaw), sp = Math.sin(pitch), cp = Math.cos(pitch);
    const sr = Math.sin(roll), cr = Math.cos(roll);
    const X = [cr * cy + sr * sp * sy, -sr * cp, cr * sy - sr * sp * cy];
    const Y = [sr * cy - cr * sp * sy,  cr * cp, sr * sy + cr * sp * cy];
    const Z = [-cp * sy, -sp, cp * cy];
    // Stable far-to-near bin sort. The depth range is specific to this sample.
    histogram.fill(0);
    for (let j = 0, i = 0; i < count; i++, j += stride) {
      const z = Z[0] * f[j] + Z[1] * f[j + 1] + Z[2] * f[j + 2];
      const key = Math.min(bins - 1, Math.max(0, ((z + 1.6) * (bins / 3.2)) | 0));
      histogram[key]++;
      keys[i] = key;
    }
    let n = 0;
    for (let i = 0; i < bins; i++) {
      const length = histogram[i];
      histogram[i] = n;
      n += length;
    }
    for (let i = 0; i < count; i++) order[histogram[keys[i]]++] = i;
    painter({X, Y, data, f, order, width, height, px, phase, points, changed: data !== last});
    last = data;
  };
}

function gpu(gl) {
  function link(vertex, fragment) {
    const program = gl.createProgram();
    for (const [kind, text] of [[gl.VERTEX_SHADER, vertex], [gl.FRAGMENT_SHADER, fragment]]) {
      const shader = gl.createShader(kind);
      gl.shaderSource(shader, text);
      gl.compileShader(shader);
      if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) throw Error(gl.getShaderInfoLog(shader));
      gl.attachShader(program, shader);
      gl.deleteShader(shader);
    }
    gl.bindAttribLocation(program, 0, "pos");
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS)) throw Error(gl.getProgramInfoLog(program));
    const uniform = name => gl.getUniformLocation(program, name);
    return {program, uniform};
  }
  const water = link(
    `
      attribute vec2 pos;
      varying vec2 uv;
      void main(){
        gl_Position = vec4(pos, 0., 1.);
        uv = pos;
      }`, `
      precision highp float;
      varying vec2 uv;
      uniform float t, aspect;
      float hash(vec2 v) {
        vec3 p = fract(vec3(v.xyx) * vec3(.1031,.1030,.0973));
        p += dot(p, p.yzx + 33.33);
        return fract((p.x + p.y) * p.z);
      }
      float grain(vec2 xy) {
        vec2 i = floor(xy), f = fract(xy);
        f *= f * (3. - 2. * f);
        return mix(mix(hash(i), hash(i+vec2(1,0)), f.x),
                   mix(hash(i+vec2(0,1)), hash(i+vec2(1,1)), f.x), f.y);
      }
      void main() {
        vec2 p = vec2(uv.x*aspect, uv.y);
        vec2 drift = vec2(sin(t), cos(t)) * .13;
        vec2 q = p * vec2(1.45,2.45);
        vec2 wobble = vec2(grain(q + drift), grain(q.yx * 1.12 - drift));
        q += 1.7 * wobble + .28*drift;
        float field = .75*grain(q) + .25*grain(2.15*q + drift);
        float light = .57 + .30*uv.y - .27*uv.x + .40*(field-.55);
        vec3 col = mix(vec3(.018,.105,.151), vec3(.024,.36,.40), clamp(light,0.,1.));
        float caustic = 1. / (1. + 4400.*pow(abs(field-.53),2.));
        vec2 r = q*1.67 + .28*sin(q.yx*3.+t);
        float glint = 1. / (1. + 11500.*pow(abs(grain(r)-.6),2.));
        col += vec3(.22,.67,.63) * ((.047+.11*light)*caustic+.052*glint);
        col += vec3(.055,.115,.1) * pow(light*.88+.18,2.);
        vec2 cell = (p+drift*.21)*12.;
        vec2 id = floor(cell);
        vec2 offset = vec2(hash(id+.3),hash(id+3.2))*.74+.13;
        float glow = max(0.,sin(t + 6.28*hash(id)));
        float dist = length(fract(cell)-offset);
        col += vec3(.5,.91,.86)*max(.0,.1+.9*glow)*step(.81,hash(id+4.))*
               (1.-smoothstep(.005,.04+.025*glow,dist))*.62;
        col *= 1. - .40 * smoothstep(.27,1.85,dot(uv,uv));
        col += (hash(gl_FragCoord.xy)-.5) * .023;
        gl_FragColor = vec4(col, 1.);
      }`);
  const fish = link(
    `
      attribute vec4 pos;
      attribute vec4 rgba;
      varying mediump vec4 color;
      uniform vec3 xAxis, yAxis;
      uniform vec2 scale;
      uniform float px, shadow;
      uniform mediump float dots;
      void main() {
        vec2 p = vec2(dot(pos.xyz,xAxis),dot(pos.xyz,yAxis));
        p += shadow * vec2(.022, .088);
        gl_Position = vec4(p*scale,0.,1.);
        float radius = px * pos.w;
        gl_PointSize = mix(max(1.4, radius*(5.8+shadow*7.)), max(1.24,radius*.70), dots);
        color = mix(rgba, vec4(.003,.042,.083,.013*rgba.a), shadow);
      }`, `
      precision mediump float;
      varying mediump vec4 color;
      uniform mediump float dots;
      void main(){
        vec2 d = (gl_PointCoord-.5)*2.;
        float d2 = dot(d,d);
        if (d2>1.) discard;
        float alpha = mix(color.a*exp(-4.205*d2), 1.-smoothstep(.62,1.,d2), dots);
        gl_FragColor = vec4(color.rgb, alpha);
      }`);
  const quad = gl.createBuffer(), vertices = gl.createBuffer(), index = gl.createBuffer();
  const rgba = gl.getAttribLocation(fish.program, "rgba");
  gl.bindBuffer(gl.ARRAY_BUFFER, quad);
  gl.bufferData(gl.ARRAY_BUFFER, new Float32Array([-1,-1,3,-1,-1,3]), gl.STATIC_DRAW);
  gl.enableVertexAttribArray(0);
  gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
  const u = Object.fromEntries(["xAxis","yAxis","px","scale","shadow","dots"]
    .map(key => [key,fish.uniform(key)]));
  return ({X, Y, data, order, width, height, px, phase, points, changed}) => {
    gl.viewport(0, 0, width, height);
    gl.useProgram(water.program);
    gl.disable(gl.BLEND);
    gl.bindBuffer(gl.ARRAY_BUFFER, quad);
    gl.vertexAttribPointer(0, 2, gl.FLOAT, false, 0, 0);
    gl.uniform1f(water.uniform("t"), phase);
    gl.uniform1f(water.uniform("aspect"), width/height);
    gl.drawArrays(gl.TRIANGLES, 0, 3);

    gl.useProgram(fish.program);
    gl.bindBuffer(gl.ARRAY_BUFFER, vertices);
    if (changed) gl.bufferData(gl.ARRAY_BUFFER, data, gl.DYNAMIC_DRAW);
    gl.vertexAttribPointer(0, 4, gl.FLOAT, false, 32, 0);
    gl.enableVertexAttribArray(rgba);
    gl.vertexAttribPointer(rgba, 4, gl.UNSIGNED_BYTE, true, 32, 24);
    gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, index);
    gl.bufferData(gl.ELEMENT_ARRAY_BUFFER, order, gl.DYNAMIC_DRAW);
    gl.uniform1f(u.px, px);
    gl.uniform1f(u.dots, Number(points));
    gl.uniform2f(u.scale, 2*px/width, -2*px/height);
    gl.uniform3fv(u.xAxis, X);
    gl.uniform3fv(u.yAxis, Y);
    gl.enable(gl.BLEND);
    if (!points) {
      gl.uniform1f(u.shadow, 1);
      gl.drawElements(gl.POINTS, order.length, gl.UNSIGNED_SHORT, 0);
    }
    gl.uniform1f(u.shadow, 0);
    gl.drawElements(gl.POINTS, order.length, gl.UNSIGNED_SHORT, 0);
    gl.disableVertexAttribArray(rgba);
  };
}

// No WebGL required. Use a smaller software raster with the same sorted data.
function software(ctx) {
  const gauss = Float32Array.from({length: 1025}, (_, i) => Math.exp(-4.205 * i/1024));
  let water, frame;
  return ({X, Y, data, f, order, width, height, px, points}) => {
    if (!water || water.width !== width || water.height !== height) {
      const g = ctx.createRadialGradient(width*.25,height*.2,0,width*.4,height*.42,width*.67);
      g.addColorStop(0,"#236f79");
      g.addColorStop(1,"#062233");
      ctx.fillStyle = g;
      ctx.fillRect(0,0,width,height);
      water = ctx.getImageData(0,0,width,height);
      frame = ctx.createImageData(width,height);
    }
    const buf = frame.data;
    buf.set(water.data);
    for (let k = 0; k < order.length; k++) {
      const j = stride*order[k], c = j*4+24;
      const x = width/2 + px*(X[0]*f[j] + X[1]*f[j+1] + X[2]*f[j+2]);
      const y = height/2 + px*(Y[0]*f[j] + Y[1]*f[j+1] + Y[2]*f[j+2]);
      const r = Math.max(.9, f[j+3]*px*(points ? .32 : 2.9));
      const inv = 1024/(r*r);
      for (let a = Math.max(0,Math.ceil(y-r)); a <= Math.min(height-1,y+r); a++) {
        for (let b = Math.max(0,Math.ceil(x-r)); b <= Math.min(width-1,x+r); b++) {
          const e = (((a-y)**2 + (b-x)**2)*inv)|0;
          if (e > 1024) continue;
          const opacity = points ? .95 : gauss[e]*data[c+3]/255;
          const pixel = 4*(a*width+b);
          for (let l = 0; l < 3; l++)
            buf[pixel+l] += opacity*(data[c+l]-buf[pixel+l]);
        }
      }
    }
    ctx.putImageData(frame,0,0);
  };
}
