// SPDX-License-Identifier: MIT
// One native 16-byte record per WebGL point. This is shallow, single-view
// relief. The sloped surface can catch light and move in parallax on tilt.
// The water and contact shadow are rendered locally, outside the bitstream.
import {paint} from "./software.mjs";

const sky = String.raw`
  precision highp float;
  varying vec2 uv;
  uniform float phase, aspect, mode;
  uniform vec2 tilt;
  float hash(vec2 p) {
    vec3 q = fract(vec3(p.xyx) * vec3(.1031, .103, .0973));
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
  }
  float grain(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f *= f*(3.-2.*f);
    return mix(mix(hash(i),hash(i+vec2(1,0)),f.x),
               mix(hash(i+vec2(0,1)),hash(i+vec2(1)),f.x),f.y);
  }
  float threads(vec2 p, float t) {
    // Deform a pair of contour lines. One broad, one much finer.
    vec2 d = vec2(sin(t), cos(t));
    vec2 q = p + .61*vec2(grain(1.4*p+.38*d),grain(p.yx-.32*d));
    float a = grain(q+.09*d) + .19*grain(q*1.92+d*.28) - .55;
    float b = grain(q*1.71-.13*d) + .14*grain(q.yx*3.15+.07*d) - .47;
    return .58/(1.+2100.*a*a)+.35/(1.+2900.*b*b);
  }
  void main() {
    vec2 p = vec2(uv.x*aspect,uv.y) + tilt*.17;
    vec2 d = vec2(sin(phase),cos(phase));
    float edge = 1.-.35*smoothstep(.1,1.98,dot(uv,uv));
    float grainy = (hash(gl_FragCoord.xy)-.5)*.018;
    if (mode>0.5) {
      vec2 grid = abs(fract(p*9.)-.5);
      float g = .008*smoothstep(.475,.495,max(grid.x,grid.y));
      gl_FragColor = vec4(edge*vec3(.043,.096,.132)+g+grainy,1.);
      return;
    }
    vec2 rough = vec2(grain(p*1.5+d*.24),grain(p*1.9-d*.13));
    float glow = 1.-smoothstep(.0,2.2,length(p-vec2(-.7,.48)));
    float shafts = grain(vec2((p.x-.54*p.y)*3.+.22*d.x,p.y*.65));
    float light = clamp(.15+.29*uv.y+.5*glow+.4*rough.x+.16*shafts-.19,0.,1.);
    vec3 col = mix(vec3(.013,.119,.168),vec3(.035,.415,.45),light);
    col += vec3(.03,.09,.075)*pow(glow,2.)*shafts;
    vec2 q = p*vec2(1.6,2.2) + .27*rough;
    float line = threads(q,phase);
    col += vec3(.32,.79,.73)*line*(.035+.23*light);
    // Sparse glints in a second plane of water. Both ends of phase match.
    vec2 cell = (p+.032*d+tilt*.03)*10.7;
    vec2 id = floor(cell);
    vec2 offset = .16+.68*vec2(hash(id+.22),hash(id+3.2));
    float radius = length(fract(cell)-offset);
    float a = max(0.,sin(phase*2.+6.283*hash(id+2.)));
    col += vec3(.65,1.,.91) * step(.84,hash(id)) *
      (.13+.73*a)*(1.-smoothstep(.003,.014+.036*a,radius));
    gl_FragColor = vec4(col*edge+grainy,1.);
  }
`;

const vertex = String.raw`
  attribute vec3 xyz;
  attribute vec2 slope;
  attribute vec4 shape, ink;
  uniform vec2 plane, tilt;
  uniform float px, mode, shadow;
  varying mediump vec4 color;
  varying mediump vec2 direction, ratios;
  void main() {
    float z=clamp((32000.-xyz.z)/2350.,0.,1.);
    vec2 p=xyz.xy/16.-vec2(640.,384.);
    float a=(shape.z-127.5)/40.58;
    direction=vec2(cos(a),sin(a));
    vec2 v=tilt;
    // Orthographic camera, x/y foreshortening plus shallow Z parallax.
    p -= .49 * dot(p,v)*v;
    p += v*(94.*z-25.);
    p += shadow*(vec2(13.,22.) + v*46. + vec2(13.,18.)*z);
    gl_Position=vec4(p*plane,0.,1.);
    vec3 n=normalize(vec3((slope-128.)*.037,1.));
    vec3 sun=normalize(vec3(-.54+2.2*v.x,-.68+2.2*v.y,1.));
    float l=max(0.,dot(n,sun));
    vec3 albedo=ink.rgb;
    vec3 c=albedo*(vec3(.91,.945,.973)+vec3(.142,.105,.065)*l);
    c+=vec3(.056,.035,.009)*pow(max(dot(n,normalize(sun+vec3(0.,0.,1.))),0.),12.)*z;
    if (mode>1.5) {
      c=mix(vec3(.12,.35,.43),vec3(.34,.76,.69),smoothstep(.0,.58,z));
      c=mix(c,vec3(1.,.83,.54),smoothstep(.48,.99,z));
    }
    if (mode>.5 && mode<1.5) {
      gl_PointSize=max(1.25,px*shape.x*.018);
      color=vec4(.1+.95*albedo,1.);
      ratios=vec2(1.);
    } else {
      vec2 sigma=shape.xy*(px/30.)*(1.+1.27*shadow);
      gl_PointSize=max(1.5,6.*max(sigma.x,sigma.y));
      ratios=.5*gl_PointSize / max(vec2(.14),sigma);
      color=mix(vec4(c,1.62*ink.a),vec4(.002,.045,.076,.032*ink.a),shadow);
    }
  }
`;

const fragment = String.raw`
  precision mediump float;
  uniform highp float mode;
  varying vec4 color;
  varying vec2 direction, ratios;
  void main() {
    vec2 d=gl_PointCoord*2.-1.;
    if (mode>.5 && mode<1.5) {
      if (dot(d,d)>1.) discard;
      gl_FragColor=color;
    } else {
      d=vec2(dot(d,direction),dot(d,vec2(-direction.y,direction.x)))*ratios;
      float r=dot(d,d);
      if(r>9.)discard;
      gl_FragColor=vec4(color.rgb,min(1.,color.a*exp(-.5*r)));
    }
  }
`;

function make(gl, vs, fs, names) {
  const program = gl.createProgram();
  for (const [type, text] of [[gl.VERTEX_SHADER,vs],[gl.FRAGMENT_SHADER,fs]]) {
    const shader = gl.createShader(type);
    gl.shaderSource(shader, text);
    gl.compileShader(shader);
    if (!gl.getShaderParameter(shader, gl.COMPILE_STATUS)) throw Error(gl.getShaderInfoLog(shader));
    gl.attachShader(program, shader);
    gl.deleteShader(shader);
  }
  names.forEach((name, i) => gl.bindAttribLocation(program, i, name));
  gl.linkProgram(program);
  if (!gl.getProgramParameter(program,gl.LINK_STATUS)) throw Error(gl.getProgramInfoLog(program));
  const uniforms = {};
  for (let i = 0; i < gl.getProgramParameter(program,gl.ACTIVE_UNIFORMS); i++) {
    const name = gl.getActiveUniform(program,i).name;
    uniforms[name] = gl.getUniformLocation(program,name);
  }
  return {program, uniforms};
}

export function showaRenderer(canvas, capacity, maxWidth = 1680) {
  const gl = canvas.getContext("webgl",{alpha:false, antialias:false, depth:false, powerPreference:"low-power"});
  const fallback = gl ? null : canvas.getContext("2d");
  let last, stage, surface, quad, sites;
  if (gl) {
    stage = make(gl, "attribute vec2 pos; varying vec2 uv; void main(){uv=pos;gl_Position=vec4(pos,0.,1.);}",
                 sky, ["pos"]);
    surface = make(gl, vertex, fragment, ["xyz","slope","shape","ink"]);
    quad = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER,quad);
    gl.bufferData(gl.ARRAY_BUFFER,new Float32Array([-1,-1, 3,-1, -1,3]),gl.STATIC_DRAW);
    sites = gl.createBuffer();
    gl.bindBuffer(gl.ARRAY_BUFFER,sites);
    gl.bufferData(gl.ARRAY_BUFFER,capacity*16,gl.DYNAMIC_DRAW);
    gl.blendFunc(gl.SRC_ALPHA,gl.ONE_MINUS_SRC_ALPHA);
  }
  return (data, {yaw, pitch, points, depth, phase}) => {
    const box = canvas.getBoundingClientRect();
    if (!box.width || !box.height) return;
    const scale = Math.min(2.25, window.devicePixelRatio || 1, (gl?maxWidth:880)/box.width);
    const w = Math.round(box.width*scale), h = Math.round(box.height*scale);
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }
    const px = Math.min(w/1250,h/954);
    const mode = depth ? 2 : points ? 1 : 0;
    if (!gl) return paint(fallback,data,{mode, yaw, pitch, phase, px});
    gl.viewport(0,0,w,h);
    gl.disable(gl.BLEND);
    gl.useProgram(stage.program);
    gl.bindBuffer(gl.ARRAY_BUFFER,quad);
    for (let i=1; i<4; i++) gl.disableVertexAttribArray(i);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0,2,gl.FLOAT,false,0,0);
    const u = stage.uniforms;
    gl.uniform1f(u.aspect,w/h);
    gl.uniform1f(u.phase,phase);
    gl.uniform1f(u.mode,mode);
    gl.uniform2f(u.tilt,yaw,pitch);
    gl.drawArrays(gl.TRIANGLES,0,3);
    gl.useProgram(surface.program);
    gl.bindBuffer(gl.ARRAY_BUFFER,sites);
    if (last !== data) gl.bufferSubData(gl.ARRAY_BUFFER,0,data);
    last = data;
    for (let i=1; i<4; i++) gl.enableVertexAttribArray(i);
    gl.vertexAttribPointer(0,3,gl.UNSIGNED_SHORT,false,16,0);
    gl.vertexAttribPointer(1,2,gl.UNSIGNED_BYTE,false,16,6);
    gl.vertexAttribPointer(2,4,gl.UNSIGNED_BYTE,false,16,8);
    gl.vertexAttribPointer(3,4,gl.UNSIGNED_BYTE,true,16,12);
    const v = surface.uniforms;
    gl.uniform1f(v.px,px);
    gl.uniform2f(v.plane,2*px/w,-2*px/h);
    gl.uniform2f(v.tilt,yaw,pitch);
    gl.uniform1f(v.mode,mode);
    gl.enable(gl.BLEND);
    if (!mode) {
      gl.uniform1f(v.shadow,1);
      gl.drawArrays(gl.POINTS,0,data.length/16);
    }
    gl.uniform1f(v.shadow,0);
    gl.drawArrays(gl.POINTS,0,data.length/16);
  };
}
