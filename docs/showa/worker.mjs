// SPDX-License-Identifier: MIT
import {openShowa} from "./reader.mjs";
let sample;
self.onmessage = async ({data: request}) => {
  try {
    if (request === "open") {
      const response = await fetch(new URL("./showa.wsp", import.meta.url));
      if (!response.ok) throw Error("Failed to fetch Showa");
      sample = await openShowa(await response.arrayBuffer());
      const {entries, count, raw, ticks, fps} = sample;
      self.postMessage({entries, count, raw, ticks, fps});
    } else if (Number.isInteger(request?.probe)) {
      const probe = request.probe;
      const drawing = sample.decode(probe), prediction = sample.prediction(probe);
      self.postMessage({probe, drawing, prediction}, [drawing.buffer, prediction.buffer]);
    } else if (request === "verify") {
      const total = await sample.verify((checked, bytes) => self.postMessage({checked, bytes}));
      self.postMessage({verified: total});
    } else {
      const drawing = sample.decode(request);
      self.postMessage({index: request, drawing}, [drawing.buffer]);
    }
  } catch (e) {
    self.postMessage({error: e.message});
  }
};
