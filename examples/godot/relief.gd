# SPDX-License-Identifier: MIT
# Godot 4.5+ Compatibility viewer for both registered samples. See docs/Godot.md.
extends SceneTree

var tick_count := 96
var showa := false
const DRAWINGS := 48
const FPS := 24.0
const EXTRA_SEEKS := [7, 87, 24, 0]

var feed
var metadata: Dictionary
var ticks: Array[int] = []
var counts: Array[int] = []
var batch := MultiMesh.new()
var fish := ShaderMaterial.new()
var pond := ShaderMaterial.new()
var shade := ShaderMaterial.new()
var shadow: MultiMeshInstance3D
var checked: Dictionary = {}
var seen: Dictionary = {}
var bound: ImageTexture
var current := -1
var visible_tick := 0
var rows := 0
var elapsed := 0.0
var metal := false
var frozen := false
var dots := false
var lit := true
var tilt := Vector2.ZERO
var checking := false
var sample := 0
var waiting := false
var done := false
var capture := ""

func fail(message: String):
    push_error(message)
    done = true
    quit(1)

func open_sample(path: String) -> bool:
    var input := FileAccess.open(path, FileAccess.READ)
    if input == null:
        return false
    var magic := input.get_buffer(4).get_string_from_ascii()
    if magic not in ["WSP3", "WSP4", "WSP5", "WSP6"] or (metal and magic != "WSP6"):
        return false
    for value in [DRAWINGS, 16, 24, 1]:
        if input.get_32() != value:
            return false
    var grid := Vector2i(input.get_32(), input.get_32())
    showa = grid == Vector2i(1280, 800)
    if not showa and grid != Vector2i(768, 480):
        return false
    tick_count = 144 if showa else 96
    input.close()
    var cls := "WindMetal" if metal else "WindStream"
    var file := "res://wind_metal.gdextension" if metal else "res://wind.gdextension"
    if not ClassDB.class_exists(cls):
        if GDExtensionManager.load_extension(file) != GDExtensionManager.LOAD_STATUS_OK:
            return false
    feed = ClassDB.instantiate(cls)
    if metal:
        var shader := ProjectSettings.globalize_path("res://reconstruct.metal")
        metadata = feed.start(path, shader, 4, true)
    else:
        metadata = feed.start(path)
    if metadata.size() != DRAWINGS:
        return false
    var capacity := 0
    for i in DRAWINGS:
        var entry: Array = metadata.get(ticks.size(), [])
        var hold := 3 if showa else 1 + i % 3
        if entry.size() != 4 or entry[0] != i or entry[3] != hold:
            return false
        counts.append(entry[1])
        capacity = maxi(capacity, entry[1])
        for _j in entry[3]:
            ticks.append(i)
    rows = ceili(capacity / 512.0)
    batch.mesh = QuadMesh.new()
    batch.mesh.material = fish
    batch.transform_format = MultiMesh.TRANSFORM_3D
    batch.instance_count = capacity
    batch.visible_instance_count = 0
    return ticks.size() == tick_count and feed.prime(0)

func _initialize():
    var args := OS.get_cmdline_user_args()
    metal = args.has("--metal")
    checking = args.has("--verify")
    if args.has("--capture"):
        var i := args.find("--capture") + 1
        if i >= args.size() or not args[i].ends_with(".png") or FileAccess.file_exists(args[i]):
            fail("Supply a new PNG filename for --capture")
            return
        capture = args[i]
    if metal and (OS.get_name() != "macOS" or RenderingServer.get_current_rendering_method() != "gl_compatibility"):
        fail("Use --metal on macOS with the Compatibility renderer or omit it for CPU decoding")
        return
    if args.is_empty() or not open_sample(args[0]):
        fail("Expected a registered pond stream and its matching extension. See docs/Godot.md")
        return
    var camera := Camera3D.new()
    camera.position.z = 3.0
    root.add_child(camera)
    pond.render_priority = -90
    pond.shader = load("res://pond_water.gdshader")
    var background := MeshInstance3D.new()
    background.mesh = QuadMesh.new()
    background.material_override = pond
    root.add_child(background)
    fish.render_priority = 5
    fish.shader = load("res://relief.gdshader")
    var surface := MultiMeshInstance3D.new()
    batch.custom_aabb = AABB(Vector3(-2,-2,-2), Vector3(4,4,4))
    surface.multimesh = batch
    root.add_child(surface)
    # Share the current batch and its texture. No second decode or upload.
    shadow = MultiMeshInstance3D.new()
    shadow.multimesh = batch
    shade.shader = fish.shader
    for mat in [fish, shade]:
        mat.set_shader_parameter("showa", showa)
    shade.render_priority = -5
    shade.set_shader_parameter("shadow_pass", true)
    shadow.material_override = shade
    root.add_child(shadow)
    root.window_input.connect(_input)
    root.title = "WindSplat  ·  " + ("Showa" if showa else "Registered koi") + "  /  " + ("Metal" if metal else "CPU") + "  ·  Drag to tilt    Space to pause    D for dots    L for light    ← → to step"

func present(index: int) -> bool:
    if metal:
        # Keep the visible texture bound until the other page is ready.
        var next: ImageTexture = feed.gpu_page(index, bound)
        if next == null:
            return false
        bound = next
    else:
        var data: PackedByteArray = feed.page(index)
        if data.size() != counts[index] * 16:
            return false
        # Four RGBA texels per splat. Draw only the valid prefix of each page.
        if data.resize(rows * 8192) != OK:
            return false
        var image := Image.create_from_data(2048, rows, false, Image.FORMAT_RGBA8, data)
        if bound == null:
            bound = ImageTexture.create_from_image(image)
        else:
            bound.update(image)
    fish.set_shader_parameter("records", bound)
    shade.set_shader_parameter("records", bound)
    batch.visible_instance_count = counts[index]
    current = index
    return true

func _process(dt) -> bool:
    if done or waiting:
        return false
    var tick := floori(elapsed * FPS) % tick_count
    if checking:
        if sample == tick_count + EXTRA_SEEKS.size():
            var stats: Dictionary = feed.stats()
            if checked.size() != DRAWINGS or seen.size() != DRAWINGS or stats.get("requests", -1) != DRAWINGS + EXTRA_SEEKS.size():
                fail("Expected 48 distinct drawings and one request per drawing plus four seeks")
                return false
            print("WSP_RELIEF_OK ", sample, " frames ", stats)
            done = true
            quit()
            return false
        tick = sample if sample < tick_count else EXTRA_SEEKS[sample - tick_count]
    visible_tick = tick
    var index := ticks[tick]
    if current != index and not present(index):
        fail("Cannot present pond drawing " + str(index))
        return false
    # Water moves on held ticks in playback. Freeze it during verification so a
    # repeated drawing must have the same pixels, even after a backward seek.
    pond.set_shader_parameter("phase", 0.0 if checking else TAU * tick / tick_count)
    if checking or (not capture.is_empty() and tick >= 12):
        waiting = true
        RenderingServer.frame_post_draw.connect(read_frame, CONNECT_ONE_SHOT)
    if not frozen:
        elapsed = fmod(elapsed + dt, tick_count / FPS)
    return false

func read_frame():
    var image := root.get_texture().get_image()
    if image == null or image.is_empty():
        fail("A real graphics window is required for --verify")
        return
    if not capture.is_empty() and (not checking or sample == 12):
        if image.save_png(capture) != OK:
            fail("Cannot write capture")
            return
        capture = ""
    if checking:
        var context := HashingContext.new()
        context.start(HashingContext.HASH_SHA256)
        context.update(image.get_data())
        var digest := context.finish().hex_encode()
        if checked.has(current) and checked[current] != digest:
            fail("A held or revisited drawing changed")
            return
        # The water alone is blue-green. Check both sides of the lone Showa
        # or, on the procedural sample, the separate upper and lower fish.
        var visible := [0, 0]
        var size := image.get_size()
        for y in range(1, 36):
            for x in range(1, 64):
                var color := image.get_pixel(int(x * size.x / 64.0), int(y * size.y / 36.0))
                if color.r > .58 and color.r - color.b > .18:
                    var first_side := x < 28 if showa else y < 18
                    visible[0 if first_side else 1] += 1
        if mini(visible[0], visible[1]) < 18:
            fail("The registered koi did not draw across the expected regions")
            return
        checked[current] = digest
        seen[digest] = true
        print("WSP_PIXEL ", sample, " ", current, " ", digest)
        sample += 1
    waiting = false

func _input(event):
    if event is InputEventKey and event.pressed and event.keycode == KEY_ESCAPE:
        quit(1 if checking else 0)
        return
    if checking:
        return
    if event is InputEventMouseMotion and event.button_mask & MOUSE_BUTTON_MASK_LEFT:
        tilt = (tilt + event.relative * .004).limit_length(.32)
        fish.set_shader_parameter("tilt", tilt)
        shade.set_shader_parameter("tilt", tilt)
    if event is InputEventKey and event.pressed and not event.echo:
        match event.keycode:
            KEY_SPACE:
                frozen = not frozen
                elapsed = (visible_tick + .25) / FPS
            KEY_D:
                dots = not dots
                fish.set_shader_parameter("dots", dots)
                shadow.visible = not dots
            KEY_L:
                lit = not lit
                fish.set_shader_parameter("light_enabled", lit)
            KEY_R:
                tilt = Vector2.ZERO
                fish.set_shader_parameter("tilt", tilt)
                shade.set_shader_parameter("tilt", tilt)
            KEY_LEFT, KEY_RIGHT:
                frozen = true
                var tick := posmod(visible_tick + (1 if event.keycode == KEY_RIGHT else -1), tick_count)
                elapsed = (tick + .25) / FPS

func _finalize():
    feed = null
