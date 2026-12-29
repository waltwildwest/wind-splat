// SPDX-License-Identifier: MIT
import {openPond} from "./reader.mjs";

let pond;
self.onmessage = async ({data: index}) => {
  try {
    if (index === "open") {
      const response = await fetch(new URL("./koi.wsp", import.meta.url));
      if (!response.ok) throw new Error("Pond download failed");
      pond = await openPond(await response.arrayBuffer());
      const {entries, count, fps, raw} = pond;
      self.postMessage({entries, count, fps, raw});
    } else {
      const drawing = pond.decode(index);
      self.postMessage({index, drawing}, [drawing.buffer]);
    }
  } catch (error) {
    self.postMessage({error: error.message});
  }
};
