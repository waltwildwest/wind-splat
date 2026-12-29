// SPDX-License-Identifier: MIT
// CPU fallback and the small diagrams below the player. Guide modes use the
// real, pre-addition predictor from src/lattice.inc, in final painter order.
const clamp = a => Math.max(0, Math.min(1, a));
export const signed = n => ((n + 128) & 255) - 128;

export function paint(ctx, data, {mode = 0, yaw = 0, pitch = 0, phase = 0, px, guide} = {}) {
  const {width:w, height:h} = ctx.canvas;
  px ??= Math.min(w/1190,h/792);
  const probe = mode > 2;
  if (!mode) {
    const grad = ctx.createRadialGradient(w*.23,h*.29,0,w*.45,h*.5,w*.59);
    grad.addColorStop(0,"#177f86");
    grad.addColorStop(1,"#042733");
    ctx.fillStyle = grad;
    ctx.fillRect(0,0,w,h);
    ctx.fillStyle = "#a1ead89c";
    for (let k=1; k<45; k++) {
      const x = w*((k*.618)%1+.013*Math.sin(phase+k));
      const y = h*((k*.774)%1+.015*Math.cos(phase+.75*k));
      ctx.fillRect(x,y,k%3===0?2:1,1);
    }
  } else {
    ctx.fillStyle = mode === 4 ? "#0b1e27" : probe ? "#10434c" : "#0d202c";
    ctx.fillRect(0,0,w,h);
  }
  const frame = ctx.getImageData(0,0,w,h), pixels = frame.data;
  const p = new DataView(data.buffer,data.byteOffset,data.length);
  const sx=-.54+2.2*yaw, sy=-.68+2.2*pitch;
  const invSun=1/Math.sqrt(1+sx*sx+sy*sy);
  for (let i=0, j=0; i<data.length; i+=16, j+=4) {
    const z=clamp((32000-p.getUint16(i+4,true))/2350);
    const x=p.getUint16(i,true)/16-640, y=p.getUint16(i+2,true)/16-384;
    const d=94*z-25-.49*(x*yaw+y*pitch);
    const cx=w*.5+(x+yaw*d)*px, cy=h*.5+(y+pitch*d)*px;
    let r=data[i+12], g=data[i+13], b=data[i+14];
    if (mode===1) {
      if (cx<0 || cx>=w || cy<0 || cy>=h) continue;
      const off=(Math.floor(cy)*w+Math.floor(cx))*4;
      pixels[off]=r+22; pixels[off+1]=g+22; pixels[off+2]=b+22;
      continue;
    }
    if (mode===0) {
      const nx=(data[i+6]-128)*.037, ny=(data[i+7]-128)*.037;
      const l=clamp((1+nx*sx+ny*sy)*invSun/Math.sqrt(1+nx*nx+ny*ny));
      r*=.91+.142*l; g*=.945+.105*l; b*=.973+.065*l;
    } else if (mode===2) {
      const a=clamp(z/.58), t=clamp((z-.48)/.51);
      r=(31+56*a)*(1-t)+255*t; g=(89+105*a)*(1-t)+212*t; b=(110+66*a)*(1-t)+138*t;
    } else if (mode===3) {
      r=guide[j]; g=guide[j+1]; b=guide[j+2];
    } else if (mode===4) {
      const green=g-guide[j+1];
      const radius=Math.abs(signed(green))+Math.abs(signed(r-guide[j]-green))+
                   Math.abs(signed(b-guide[j+2]-green));
      const a=clamp(Math.sqrt(radius/76));
      r=15+245*a; g=49+146*a*a; b=58+22*a;
    } else if (mode===6) {
      const t=guide[j+3];
      r=t===1?244:t===2?255:40; g=t===1?93:t===2?204:148; b=t===1?58:t===2?104:159;
    }
    // Axis-aligned Gaussian footprints are accurate for this sample's fixed
    // neutral angle. Minimum support keeps fine ink legible in the diagrams.
    const rx=Math.max(.41,px*data[i+8]/30), ry=Math.max(.41,px*data[i+9]/30);
    const amp=data[i+15]/255*1.62;
    const xmin=Math.max(0,Math.floor(cx-3*rx)), xmax=Math.min(w,Math.ceil(cx+3*rx));
    const ymin=Math.max(0,Math.floor(cy-3*ry)), ymax=Math.min(h,Math.ceil(cy+3*ry));
    for (let yy=ymin; yy<ymax; yy++) {
      const v=(yy+.5-cy)/ry;
      for (let xx=xmin; xx<xmax; xx++) {
        const u=(xx+.5-cx)/rx, ds=u*u+v*v;
        if (ds>9) continue;
        const a=Math.min(1,amp*Math.exp(-.5*ds)), off=4*(yy*w+xx);
        pixels[off]+=a*(r-pixels[off]);
        pixels[off+1]+=a*(g-pixels[off+1]);
        pixels[off+2]+=a*(b-pixels[off+2]);
      }
    }
  }
  ctx.putImageData(frame,0,0);
}
