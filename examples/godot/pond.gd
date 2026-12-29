# SPDX-License-Identifier: MIT
# Launch with --script res://pond.gd -- /absolute/path/to/pond.wsp
extends SceneTree

var feed
var material := ShaderMaterial.new()
var page: ImageTexture
var elapsed := 0.0
var frame := -1
var frozen := false
var dots := false
var orbit := Vector2.ZERO
var check_dir := ""
var done := false

func _initialize():
    var args := OS.get_cmdline_user_args()
    if args.is_empty():
        push_error("Pass the path to the pond.wsp sample after --")
        quit(1)
        return
    if args.size() == 2:
        check_dir = args[1]
    if not ClassDB.class_exists(&"WindStream"):
        var status := GDExtensionManager.load_extension("res://wind.gdextension")
        if status != GDExtensionManager.LOAD_STATUS_OK:
            quit(1)
            return
    feed = ClassDB.instantiate(&"WindStream")
    var index: Dictionary = feed.start(args[0])
    if index.size() != 96:
        push_error("Use the file made by pond make")
        quit(1)
        return
    for i in 96:
        if not index.has(i) or index[i][1] != 25248:
            push_error("Unexpected pond layout")
            quit(1)
            return
    material.shader = load("res://koi.gdshader")
    var batch := MultiMesh.new()
    batch.mesh = QuadMesh.new()
    batch.mesh.material = material
    batch.transform_format = MultiMesh.TRANSFORM_3D
    batch.instance_count = index[0][1]
    batch.custom_aabb = AABB(Vector3(-2, -2, -2), Vector3(4, 4, 4))
    var surface := MultiMeshInstance3D.new()
    surface.multimesh = batch
    var camera := Camera3D.new()
    camera.position.z = 3
    root.add_child(camera)
    root.add_child(surface)
    root.window_input.connect(_input)
    root.title = "WindSplat    ·    Drag to turn    Space to pause    D for dots    ← → to step"

func _process(dt) -> bool:
    if done or not feed:
        return false
    if not frozen:
        elapsed += dt
    var next := int(elapsed * 24) % 96
    if not check_dir.is_empty():
        next = frame + 1
        if next == 96:
            done = true
            # Seek back from the end and verify the queue returns a full page.
            if not feed.prefetch(3) or feed.page(3).size() != 25248 * 32:
                quit(1)
                return false
            print("WSP_POND decoded 96 drawings and a seek ", feed.stats())
            quit()
            return false
    material.set_shader_parameter("orbit", orbit + Vector2(0.0, 0.36 * sin(elapsed * TAU / 4.0)))
    if frame == next:
        return false
    frame = next
    var bytes: PackedByteArray = feed.page(frame)
    if bytes.size() != 25248 * 32:
        quit(1)
        return false
    var rows := ceili(bytes.size() / 4096.0)
    bytes.resize(rows * 4096)
    var img := Image.create_from_data(1024, rows, false, Image.FORMAT_RGBA8, bytes)
    if page == null:
        page = ImageTexture.create_from_image(img)
        material.set_shader_parameter("records", page)
    else:
        page.update(img)
    if not check_dir.is_empty() and frame == 15:
        RenderingServer.frame_post_draw.connect(capture, CONNECT_ONE_SHOT)
    return false

func capture():
    var image := root.get_texture().get_image()
    if image.save_png(check_dir.path_join("pond.png")) != OK:
        quit(1)

func _input(event):
    if event is InputEventMouseMotion and event.button_mask & MOUSE_BUTTON_MASK_LEFT:
        orbit += event.relative * 0.008
    if event is InputEventKey and event.pressed and not event.echo:
        match event.keycode:
            KEY_ESCAPE:
                quit()
            KEY_SPACE:
                frozen = not frozen
            KEY_D:
                dots = not dots
                material.set_shader_parameter("radius", 0.19 if dots else 1.0)
            KEY_LEFT, KEY_RIGHT:
                frozen = true
                elapsed = (posmod(frame + (1 if event.keycode == KEY_RIGHT else -1), 96) + 0.25) / 24.0
