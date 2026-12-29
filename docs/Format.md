# WSP2 through WSP6 wire formats

Version 0.6.0. Multibyte values are little endian. Each stream is a fixed header, a contiguous array of directory entries and one Zstandard frame per drawing. The decoder expects the file to end at the end of the last packet. It uses CRC-32/ISO-HDLC, reflected polynomial 0xEDB88320, initial and final XOR 0xFFFFFFFF. The check value for ASCII `123456789` is 0xCBF43926.

## Header, 40 bytes

| Offset | Type | Meaning |
|---:|---|---|
| 0 | char[4] | WSP2, WSP3, WSP4, WSP5 or WSP6 |
| 4 | u32 | Number of drawings, from 1 through 1,000,000 |
| 8 | u32 | Bytes per record, 16 or 32 |
| 12, 16 | u32 each | Positive ticks-per-second numerator and denominator |
| 20, 24 | u32 each | Grid width and height in pixels, 1 to 4096 |
| 28 | u32 | Maximum group size, 1 to 64 drawings |
| 32 | u32 | Zero |
| 36 | u32 | CRC of the entire header and directory with bytes 36–39 zeroed |

## Directory, 64 bytes per drawing

| Offset | Type | Meaning |
|---:|---|---|
| 0, 4 | u32 each | Start tick, positive duration |
| 8 | u32 | Number of records N, 1 through 1,048,576 |
| 12 | u32 | Zero-based anchor index |
| 16 | u64 | Absolute packet offset |
| 24, 28 | u32 each | Compressed size and transformed size before compression |
| 32 | u32 | CRC of the original N × stride bytes, no GPU padding |
| 36 | u32 | CRC of the compressed packet |
| 40 | u32 | Transform, 0 ordered, 1 registered or 2 lattice (WSP3 through WSP6) |
| 44 | u32 | Zero except for WSP4 through WSP6 lattice flags below |
| 48 | f32[4] | Finite camera metadata, carried through unchanged |

Ticks are contiguous and the exclusive end fits in u32. A key names itself. Every other drawing names the most recent key, uses its transform, and is less than one group length from it. No recursive dependencies. Verify the compressed CRC, frame size and declared expansion before decompressing. Use only the declared output size. Check the reconstructed CRC before caching an anchor or displaying the result.

## Ordered packet

The first two u32 masks select spatial and anchor differencing. Bit i controls byte i in a record. Next come stride planes of N bytes in record order. For each plane start the running value at zero. When the spatial bit is set, add the previous running value to each encoded byte, modulo 256. Save the resulting byte as the running value. When the anchor bit is set, add the anchor byte at this record and plane, using zero for indices beyond the anchor. A nonzero anchor mask indicates a delta.

32-byte drawings may append one u32 if their transformed size is 12 + 32N. It contains six low-to-high nibbles for the first six words. Each nibble is 0–7. Zero means the normal byte transform. For a nonzero nibble, assemble four planes into a little-endian 32-bit word before prediction. Its low two mode bits select 0, 1, 2 or 3 cumulative sums over consecutive words, each initialized to zero. Bit 2 adds the corresponding anchor word afterwards. Use modulo 2^32 arithmetic. For a word-coded field, all four byte spatial bits must be clear and the four anchor bits must agree with bit 2. Unused bits are zero.

The ordered path is opaque. A typical sample record contains six little-endian floats (XYZ and three positive scales), RGBA8, and four quaternion bytes (WXYZ). The demo uses equal scales and identity rotation. No coordinate, color, endian or quaternion conversion is applied to records.

## Registered packet

This transform is specific to raster-registered, depth-sorted material. Input positions and depth are u16 followed by ten u8 fields. The 16 bytes are x, y, z, dx, dy, major, minor, angle, thickness, R, G, B and alpha. XY is in sixteenths of a pixel. Depth scale and the material interpretation are application specific.

The transformed packet contains one u32 mode, sixteen planes of N bytes, zero or more 8-byte order patches (at most 2N bytes), and optionally a motion field. Every frame starts with all predictor state zero.

1. Read the first three planes as low, middle and high address gap bytes. Prefix sum from zero. Plane 3 is the depth group, 0 through 7. The encoder increments the group whenever source depth increases, decorrelates R and B by subtracting G, and stable-sorts by address.
2. Round each grid dimension up to eight, calling the padded dimensions W and H. Set A = W × H. Registration requires 5A ≤ 2^24. Addresses must be less than 5A. For address k ≥ 4A, use row-major pixel k − 4A at its center. Otherwise tile index is floor(k / 256) in row-major 8 × 8 tiles. Bits 2–7 interleave local x and y from least to most significant, x first. The low two bits select a half-pixel offset for zero or a whole pixel coordinate for any other value. Multiply pixel coordinates by 16 before storing. See Grid::address and Grid::center in the source. When exact reconstruction is impossible, the encoder selects ordered mode.
3. The low 12 mode bits are the temporal mask. Bit 0 is depth, bit 1 reserved zero, bits 2–11 correspond to the ten u8 fields. A nonzero temporal mask indicates a delta. Match the anchor's sorted sites by address, consuming duplicates one-to-one. Unmatched sites use the spatial predictor. Bit 16 selects the optional motion lookup below. Bits above 16 are zero.
4. Assemble planes 4 and 5 into a u16 depth difference. If mode bit 13 is set, undo zigzag with `(d >> 1) ^ -(d & 1)`. Depth predicts from the matched anchor when selected, otherwise the last sorted depth. Bit 12 adds a local plane extrapolation to that spatial predictor. Use integer division toward zero for `3 * ((x-last.x)*(last.dx-128) + (y-last.y)*(last.dy-128)) / 50`. Add residual modulo 65536.
5. The remaining ten planes carry byte differences. A selected match predicts from the anchor. Otherwise predict dx and dy from their previous values unless their respective mode bits 14 and 15 are set, which predict zero. Predict the three decorrelated color values from their previous values. Predict all other fields from zero. Add residuals modulo 256.
6. Stable-sort the recovered site indices by group ascending and depth descending. Apply patches in order. Each pair of u32 values replaces one output index with a sorted site index. Both must be below N. Gather in that exact order and restore color by adding G back into R and B modulo 256. Patches preserve painter order at ties.

A motion field has two byte planes with one entry per 32 × 32 pixel tile in row-major order, rounded up at the right and bottom edges. Subtract 128 from each byte for signed X and Y displacement. Look up the anchor at the current integer pixel plus that vector. At each pixel the last site in the anchor's address order wins. Empty and out-of-range locations fall back to spatial prediction. Motion fields are valid only on deltas.

## Transform 2 · WSP3 lattice

WSP3 through WSP6 require stride 16. A WSP4, WSP5 or WSP6 entry with coding zero keeps the original WSP3 packet layout. The encoder falls back to transform 1 when the shape book or the aligned leaf representation cannot encode an otherwise registered drawing. Transform 0 is still available for arbitrary 16-byte records. The dependencies never cross transforms.

### Packet after decompression

1. Two u32 values give the number of regular sites S (0 through N) and the coded color section length C. A zero C selects three uncoded residual planes.
2. Five dictionaries follow, one per leaf exponent 0–3 and one for refinements. Each starts with a u32 count ≤ 256, then four bytes per entry in the order group, major, minor, thickness. Group is below eight. Major equals 12 exactly for refinements.
3. A delta carries three byte planes of ceil(W/32) × ceil(H/32) entries. Traverse 32-pixel blocks in row-major order. The first two planes hold horizontal and vertical displacements biased by 128 pixels. The third holds mode flags below 16. A key has no field.
4. Ten N-byte planes store three address bytes (least significant first), shape index, absolute alpha, two zigzag depth bytes (low first), slope X, slope Y and angle. The color section then stores three N-byte residual planes for R−G, G, B−G, or C bytes of entropy-coded data.
5. Remaining bytes are the same permutation corrections as in transform 1, in pairs of u32, at most 2N bytes. Restore the same blend order and undo the color transform.

### Addresses and footprints

Use the padded grid, sorted site order and center reconstruction from transform 1. Read the three address bytes as unsigned u24 code D. Start the cursor at zero.

- For i < S, scale k = D & 3, area A = 4^k. The start is (cursor + floor(D/4)) modulo 2²², inside the padded grid and aligned to A. Center index is start + floor(3A/4). Restore site ID as four times this index plus k. Advance cursor to start + A.
- Reset the cursor at i = S. Refinement pixel index is (cursor + D) modulo 2²⁴, in row-major order. Add four times the padded pixel count for the site ID. Advance to pixel index + 1.
- A regular site covers the aligned square of side 2^k containing its center. A refinement covers one pixel. Lookup keeps the latest site separately at each layer and pixel. Equal addresses are allowed. Preserve every original record.

### Prediction

Predict in decorrelated space. Byte additions wrap. The signed circular difference from a to b is ((b − a + 128) & 255) − 128. Halfway uses half that difference rounded toward zero, added to a. Spatial lookup sees only earlier sites. The initial previous point has all fields zero.

- A refinement can use the regular site under its center as parent. If that parent is as close as or closer than the last sorted site in Manhattan distance (in sixteenths of a pixel), use it for the same slope and depth projection as transform 1. Otherwise use the last sorted site. Undo zigzag and add the projected depth modulo 65536.
- Sample left and above in the same layer by one current footprint width. Predict color from the last site if neither exists, the available neighbor if only one exists, or the midpoint from left toward above. Green uses the integer floor of their average. For refinements with a parent, move one third toward its color with division toward zero, circular for R−G and B−G and ordinary for green.
- Regular angle uses the left neighbor, then above, then zero. If both are available and their circular distance is below 50, use the circular midpoint from left toward above. Refinement angle starts at zero.
- At a nonzero block mask, add the displacement to the current integer center pixel and query the independent anchor. A refinement prefers another refinement, then a regular site. A regular site queries only regular sites. Outside the grid or with no match, keep the spatial prediction.
- The low two mask bits select spatial color (0), matched color (1), or halfway from spatial to matched color (2). Value 3 is invalid. Bit 2 uses the matched angle only on equal regular scales. Bit 3 takes both matched slopes. Depth stays spatial. Add all residuals exactly.

### Color coding

For C > 0, the section contains nine tables of 256 little-endian u16 frequencies summing to 4096 per table, a stack of u16 refill words, then four little-endian u32 rANS states of at least 65536. C is even and lies between 4624 and 4624 + 6N.

Decode all green residuals first, then R−G, then B−G. For each plane start at index zero and select state i modulo four. Define magnitude as distance from zero modulo 256. Band counts how many of 2, 8, 25 are strictly below a given magnitude. Green uses table 0. R−G uses 1 + band(green magnitude). B−G uses 5 + band(max(green magnitude, 2 × R−G magnitude)).

For state x, locate x modulo 4096 in the selected table’s cumulative intervals in ascending symbol order. Output that symbol and set x to frequency × floor(x/4096) plus offset inside its interval. When x < 65536, shift it left 16 and add the last unused refill word. All states must finish at 65536 with no words left.

### Encoder choices

Block search, entropy selection, dictionary ranking, the group planner and the final Zstandard sweep are encoder choices. The group planner starts a new window after 16 eligible drawings, when accumulated candidate packets reach 48 MiB, on a cut or on leaving the lattice profile. It scores every contiguous group up to the configured limit within that window and backtracks the cheapest partition. Each delta directly references its group key. The final sweep can improve packet compression without changing the partition.

## WSP4 lattice coding

Only a transform 2 packet in WSP4 can have nonzero coding at directory offset 44. Coding 1 enables the context section with the original 32-pixel grid. Coding 3 also changes the motion grid to 16 pixels and is valid only for a delta. Reject all other nonzero values. A group can mix these forms and coding zero. Reconstruct the same anchor sites regardless of coding.

The split S, five dictionaries, optional three-plane field and final ordering patches use the WSP3 layout. For coding 3 the field has ceil(W/16) × ceil(H/16) entries per plane. The second u32 of the packet now gives the mandatory context section size C. After the field read five N-byte planes for address low, middle and high, alpha, then high byte of zigzag depth. Read C bytes, then the ordering patches.

The context section uses the same four-state rANS algorithm as WSP3 color with **41** frequency tables. C is even, between 21,008 and 21,008 + 16N inclusive. Decode the eight planes below in table order. For each plane restart the point index at zero and use state i modulo four. Each model number depends only on already decoded bytes of this point.

Let k be the low two address bits for a regular site and 4 for a refinement. Let h denote the shape index, z the low zigzag depth byte, x the slope X residual, g the green residual and r the R−G residual. Brackets give one when true and zero otherwise. Use the same circular magnitude and band function as WSP3.

| Decoded plane | Frequency table |
|---|---|
| Shape index | k |
| Low zigzag depth byte | 5 + k |
| Slope X residual | 10 + [z > 0] + [z > 3] + [z > 12] |
| Slope Y residual | 14 + 2[z > 2] + [x ≠ 0] |
| Angle residual | 18 + 2k + [h ≠ 0] |
| Green residual | 28 for refinements, otherwise 29 + 2[k > 0] + [h ≠ 0] |
| R−G residual | 33 + band(magnitude(g)) |
| B−G residual | 37 + band(max(magnitude(g), 2 × magnitude(r))) |

If g ≥ 128, negate both decoded chroma residuals modulo 256. This preserves their circular magnitudes. Apply the original WSP3 prediction, restoration and order rules. The encoder can estimate persistent identities to guide its field search. No ID, velocity, cut list or extra reference is read by the decoder.

## WSP5 footprint trees

The header, directory, direct key reference, order corrections and CRCs are unchanged. Coding values 0, 1 and 3 retain their previous meanings. Other valid codes require transform 2, bit 0 set (context coding) and bit 2 set (tree). Bit 1 selects the finer grid as in WSP4. Bit 3 uses the key tree. Bit 4 selects the expanded attribute models. No other bits are allowed. Bits 1 and 3 require a delta.

Use the WSP4 packet prefix through the five dictionaries and optional three-plane field. Follow it with one little-endian u32 tree byte count T, T bytes of range data, the original N-byte alpha and high depth planes, C bytes of rANS data and the original permutation patches. T is at least four and at most 3N. Recreate the three low-to-high address planes from the recovered sites before decoding the attributes.

### Binary coder

Each packet starts at inclusive interval [0, 2³²−1]. Read the first four bytes as one big-endian code. Each probability model starts with one positive observation out of two. Split at low + floor((high − low) × ones / total) with a wide product. A code at or below the split represents true and sets high to the split. Otherwise set low to the split plus one. Add the observation, increasing total by one. When total reaches 4096 replace ones with ceil(ones/2) and total with 2049. While the high bytes of low and high agree, shift both left by a byte, filling low with zero and high with 255. Shift the code left by a byte and append the next input byte. Keep the low 32 bits. The encoder terminates with the four big-endian bytes of low. Require exact byte consumption and final code equal to low.

### Base layer

Walk the padded grid's 8 × 8 roots in raster order. Recurse in Morton quadrant order, top left, top right, bottom left, bottom right. At exponent k the side is 2^k. States 0, 1, 2 and 3 mean empty, single leaf, full branch and partial branch. A full branch fills every pixel. A partial branch covers some but not all pixels. Absent nodes, including descendants of unsplit leaves, have state zero.

For a temporal tree, rebuild the independent key's hierarchy from its sorted regular sites. Skip repeated centers for coverage. The key must have disjoint base footprints except for repeats. Never use the previous delta. Fetch the vector of the current root's block, using zero for an inactive mask. For a node starting at (x,y), query the same level in the key at (x + dx + floor(side/2), y + dy + floor(side/2)), rounding each coordinate down to the cell boundary. Prior P is 0 for an absent node, a spatial tree or out of bounds, 1 for a leaf and 2 for either branch type. The node model M is 48k + 16P + L + 4A where L and A are the decoded states immediately left and above at the same level.

1. Unless the parent is full, read presence with M. Skip an empty subtree.
2. At k > 0 read the split bit with 192 + M + 192[parent full]. If split, inherit full coverage from a full parent. Otherwise use 576 + M to signal a partial branch. Recurse into its children. Verify the indicated coverage.
3. For a leaf, emit that aligned site. Use 768 + 2k for another copy and 769 + 2k for each subsequent continuation. Copies have separate attribute records. Emit exactly S regular sites. Recover their original WSP3 gap codes modulo 2²⁴, including the negative gap at a repeated address.

### Contour layer

For each nonempty root in raster order, let R be its state and use model 784 + 4R + 2[ink in root above] + [ink in left root] to signal any ink. For each of its eight lines, test presence with 800 + 4R + 2[nonempty row immediately above] + [rightmost bit in row of left root]. The first line uses the last row of the root above. Out-of-bounds neighbors are zero.

In a present line, walk the eight bits left to right. Let k be the base leaf exponent under the pixel, or 4 for a hole. U is the preceding row's 8-bit mask, bit zero at left. For column j let H = ((2U) >> j) & 7. Start L at the rightmost bit of the left root’s corresponding row. Use model 816 + 32k + 4H + L + 160P. Here P is the key's contour bit at the current pixel plus the block vector without rounding, zero for spatial coding and out of bounds. After a bit v, set L = (2L + v) & 3. Signaled lines and tiles must be nonempty. Enumerate set pixels in global row-major order to recover exactly N−S contour gap codes. Repeated contour pixels or contours in wholly empty roots fall back to the previous packet format at encode time.

### Optional expanded attribute models

With bit 4 the rANS section contains 100 tables in place of 41. Its length lies between 51,216 and 51,216 + 16N inclusive. Keep the WSP4 plane order and sign transform. Let M be the WSP4 model number for the lane. Let p be the magnitude of the previous decoded residual in that same lane, zero at index zero. For the shape index only its nonzero status matters. Let Q indicate a previous site of equal k with the current low address byte at most 3.

| Lane | Model |
|---|---|
| Shape index | 4k + 2[alpha = 254] + [p > 0] |
| Depth low | 20 + 2k + Q |
| Slope X | 30 + 2(M−10) + [p > 0] |
| Slope Y | 38 + 2(M−14) + [p > 0] |
| Angle | 46 + 2(M−18) + [p > 0] |
| Green | 66 + 2(M−28) + [p > 8] |
| R−G | 76 + 3(M−33) + [p > 2] + [p > 12] |
| B−G | 88 + 3(M−37) + [p > 2] + [p > 12] |

## WSP6 interleaved footprint trees

All WSP5 packet codes remain valid. WSP6 additionally allows bit 5 (value 32) only with bits 0 and 2 set on a lattice packet. Bits 1, 3 and 4 retain their meanings and restrictions. Bits 6–31 must be zero. Only the T bytes that encode the tree change. The other sections of the packet, including the 41 or 100 attribute tables, follow the WSP5 syntax. Attribute frequencies may differ because their values are stored explicitly.

Use the same traversal and model numbers as WSP5. Number its binary decisions from zero across the base and contour layers together. The decision at index i uses state i modulo 8. T is even, at least 2304 and at most 3N. The layout in order is

1. 1136 little-endian u16 frequencies for a true bit, each in [0,4096], indexed by model number.
2. A stack of little-endian u16 refill words.
3. Eight little-endian u32 states in lane order, each at least 65536.

For each decision let x be its state, w the model frequency and r = x mod 4096. Decode true if r < w. For true, replace x with floor(x/4096) × w + r. For false, replace x with floor(x/4096) × (4096 − w) + r − w. If the result is below 65536, pop the last refill word v and set x = 65536x + v. A pop with no word left is invalid. The traversal must finish with an empty stack and all states exactly 65536. Width 0 and width 4096 are valid deterministic models. Their decisions still advance the lane counter.

The reference writer counts the actual decisions per model and rounds the scaled true frequency to nearest, with half rounded up. It uses 0 for unused models, sets deterministic models to their exact endpoints and clamps mixed frequencies to [1,4095]. Start each state at 65536 and visit decisions in reverse, keeping the original lane numbering. Use interval (base, width) = (0,w) for true and (w,4096 − w) for false. When floor(x/2²⁰) ≥ width, push x mod 65536 and replace x with floor(x/65536). Then set x = floor(x/width) × 4096 + (x mod width) + base. Append the eight states after the last push.

## Implementation boundaries

All predictors are integer operations. A CRC detects accidental corruption, including a bad intermediate anchor. The codec has no encryption, authentication, file recovery or network framing. The reference decoder rejects gaps, trailing bytes, unsupported strides, long chains, unknown flag bits and out-of-bounds sizes. The format is experimental. Keep master data for future migrations.
