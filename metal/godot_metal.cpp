// SPDX-License-Identifier: MIT
#include "bridge.hpp"
#include <godot_cpp/classes/image.hpp>
#include <godot_cpp/classes/image_texture.hpp>
#include <godot_cpp/classes/rendering_server.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

namespace godot {
class WindMetal : public RefCounted {
    GDCLASS(WindMetal, RefCounted)
    std::unique_ptr<windsplat::MetalStream> stream;
    std::unique_ptr<windsplat::GLBridge> bridge;
    Ref<ImageTexture> destinations[2];
    unsigned cursor = 0;
    template <class F> bool guarded(F action) {
        try {
            if (!stream || !bridge)
                throw std::runtime_error("Metal stream closed");
            return action();
        } catch (const std::exception& e) {
            UtilityFunctions::push_error(e.what());
            return false;
        }
    }

  public:
    Dictionary start(String path, String shader, int lead = 4, bool gpuDepth = true) {
        Dictionary values;
        try {
            if (stream)
                throw std::runtime_error("Stream already open");
            stream = std::make_unique<windsplat::MetalStream>(
                path.utf8().get_data(), shader.utf8().get_data(), unsigned(lead), gpuDepth, true,
                false);
            bridge = std::make_unique<windsplat::GLBridge>(*stream);
            auto blank = Image::create_empty(2048, stream->height(), false, Image::FORMAT_RGBA8);
            if (blank.is_null())
                throw std::runtime_error("Cannot allocate blank texture");
            for (auto& tex : destinations) {
                tex = ImageTexture::create_from_image(blank);
                if (tex.is_null())
                    throw std::runtime_error("Cannot create destination page");
            }
            int i = 0;
            for (const auto& e : stream->index()) {
                Array a;
                a.push_back(i++);
                a.push_back(e.count);
                a.push_back(Vector4(e.lens[0], e.lens[1], e.lens[2], e.lens[3]));
                a.push_back(e.hold);
                values[int64_t(e.frame)] = a;
            }
        } catch (const std::exception& e) {
            values.clear();
            UtilityFunctions::push_error(e.what());
        }
        return values;
    }
    bool prime(int i) {
        return guarded([&] {
            bridge->warm();
            bridge->poll(true);
            stream->prefetch(i, true);
            return true;
        });
    }
    bool prefetch(int i) {
        return guarded([&] {
            bridge->poll();
            stream->prefetch(i);
            return true;
        });
    }
    bool ready(int i) {
        return guarded([&] {
            bridge->poll();
            return stream->ready(i);
        });
    }
    Ref<ImageTexture> gpu_page(int i, Ref<ImageTexture> bound, bool isolated = false) {
        Ref<ImageTexture> page;
        guarded([&] {
            if (destinations[cursor] == bound)
                cursor ^= 1;
            auto& tex = destinations[cursor];
            cursor ^= 1;
            auto name =
                RenderingServer::get_singleton()->texture_get_native_handle(tex->get_rid(), false);
            if (!name || name > UINT32_MAX)
                throw std::runtime_error("Expected native GL texture name");
            bridge->present(i, GLuint(name), isolated);
            page = tex;
            return true;
        });
        return page;
    }
    Dictionary stats() {
        Dictionary out;
        if (!stream || !bridge)
            return out;
        auto s = stream->counters();
        auto b = stream->budget();
        out["requests"] = s.requests;
        out["workers"] = 1;
        out["peak_queued_bytes"] = s.peak;
        out["waits"] = s.waits;
        out["wait_us"] = s.waitUs;
        out["longest_wait_us"] = s.longestUs;
        out["inputs_bytes"] = b.inputs;
        out["scratch_bytes"] = b.scratch;
        out["surfaces_bytes"] = b.surfaces;
        out["texture_bytes"] = 2 * 8192 * stream->height();
        out["slots"] = b.slots;
        out["lookahead"] = b.slots - 2;
        out["target_ticks"] = b.targetTicks;
        out["executions"] = s.total.executions;
        out["discarded"] = s.discarded;
        out["worker_cpu_ms"] = s.total.cpuMs;
        out["prepare_ms"] = s.total.prepareMs;
        out["compute_ms"] = s.total.deviceMs;
        out["decoder_wall_ms"] = s.total.wallMs;
        out["slowest_decode_ms"] = s.slowMs;
        out["copies"] = bridge->submitted;
        out["copy_us"] = bridge->transferUs;
        out["copy_cpu_us"] = bridge->transferCpuUs;
        out["copy_max_us"] = bridge->slowestUs;
        out["forced_fences"] = bridge->forced;
        out["prior_gl_errors"] = bridge->priorGLErrors;
        return out;
    }

  protected:
    static void _bind_methods() {
        ClassDB::bind_method(D_METHOD("start", "path", "kernel", "lead", "device_depth"),
                             &WindMetal::start, DEFVAL(4), DEFVAL(true));
        ClassDB::bind_method(D_METHOD("prime", "index"), &WindMetal::prime);
        ClassDB::bind_method(D_METHOD("prefetch", "index"), &WindMetal::prefetch);
        ClassDB::bind_method(D_METHOD("ready", "index"), &WindMetal::ready);
        ClassDB::bind_method(D_METHOD("gpu_page", "index", "bound", "isolated"),
                             &WindMetal::gpu_page, DEFVAL(false));
        ClassDB::bind_method(D_METHOD("stats"), &WindMetal::stats);
    }
};
void init_metal(ModuleInitializationLevel level) {
    if (level == MODULE_INITIALIZATION_LEVEL_SCENE)
        ClassDB::register_class<WindMetal>();
}
void stop_metal(ModuleInitializationLevel) {}
} // namespace godot
extern "C" GDExtensionBool GDE_EXPORT wind_metal_init(GDExtensionInterfaceGetProcAddress proc,
                                                      GDExtensionClassLibraryPtr lib,
                                                      GDExtensionInitialization* init) {
    godot::GDExtensionBinding::InitObject obj(proc, lib, init);
    obj.register_initializer(godot::init_metal);
    obj.register_terminator(godot::stop_metal);
    obj.set_minimum_library_initialization_level(godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return obj.init();
}
