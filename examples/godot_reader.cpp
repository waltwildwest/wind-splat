// SPDX-License-Identifier: MIT
// Optional GDExtension. Call start and page from the main thread.
// Only the consumer accesses Godot objects.
#include "prefetch.hpp"
#include <cstring>
#include <godot_cpp/classes/ref_counted.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/godot.hpp>
#include <godot_cpp/variant/utility_functions.hpp>
namespace godot {
class WindStream : public RefCounted {
    GDCLASS(WindStream, RefCounted)

    std::unique_ptr<windsplat::example::Prefetch> reader;
    windsplat::Bytes data;

  public:
    Dictionary start(String path, int maxWorkers = 2) {
        Dictionary result;
        try {
            if (reader)
                throw std::runtime_error("Stream already open");
            reader =
                std::make_unique<windsplat::example::Prefetch>(path.utf8().get_data(), maxWorkers);
            int i = 0;
            for (const auto& e : reader->index()) {
                Array a;
                a.push_back(i++);
                a.push_back(e.count);
                a.push_back(Vector4(e.lens[0], e.lens[1], e.lens[2], e.lens[3]));
                a.push_back(e.hold);
                result[int64_t(e.frame)] = a;
            }
        } catch (const std::exception& ex) {
            result.clear();
            UtilityFunctions::push_error(ex.what());
        }
        return result;
    }

    bool prefetch(int i) { return reader && reader->prefetch(i); }
    bool prime(int i) { return reader && reader->prime(i); }
    bool ready(int i) { return reader && reader->ready(i); }
    Dictionary stats() {
        Dictionary values;
        if (!reader)
            return values;
        auto s = reader->stats();
        values["requests"] = s.calls;
        values["workers"] = s.workers;
        values["peak_queued_bytes"] = s.peak;
        values["waits"] = s.waits;
        values["wait_us"] = s.wait_us;
        values["longest_wait_us"] = s.longest_us;
        return values;
    }
    PackedByteArray page(int i) {
        PackedByteArray b;
        try {
            if (!reader)
                throw std::runtime_error("Stream not open");
            reader->get(i, data);
            auto n = data.size();
#ifdef WINDSPLAT_PAD_ROWS
            n = ((n + 8191) / 8192) * 8192;
#endif
            if (b.resize(n) != OK)
                throw std::runtime_error("Buffer allocation failed");
            memcpy(b.ptrw(), data.data(), data.size());
            if (n > data.size())
                memset(b.ptrw() + data.size(), 0, n - data.size());

        } catch (const std::exception& ex) {
            UtilityFunctions::push_error(ex.what());
        }
        return b;
    }

  protected:
    static void _bind_methods() {
        ClassDB::bind_method(D_METHOD("start", "path", "max_workers"), &WindStream::start,
                             DEFVAL(2));
        ClassDB::bind_method(D_METHOD("prime", "index"), &WindStream::prime);
        ClassDB::bind_method(D_METHOD("ready", "index"), &WindStream::ready);
        ClassDB::bind_method(D_METHOD("stats"), &WindStream::stats);
        ClassDB::bind_method(D_METHOD("prefetch", "index"), &WindStream::prefetch);
        ClassDB::bind_method(D_METHOD("page", "index"), &WindStream::page);
    }
};
void init_wind(ModuleInitializationLevel level) {
    if (level == MODULE_INITIALIZATION_LEVEL_SCENE)
        ClassDB::register_class<WindStream>();
}
void stop_wind(ModuleInitializationLevel) {}
} // namespace godot
extern "C" GDExtensionBool GDE_EXPORT wind_stream_init(GDExtensionInterfaceGetProcAddress proc,
                                                       GDExtensionClassLibraryPtr lib,
                                                       GDExtensionInitialization* init) {
    godot::GDExtensionBinding::InitObject obj(proc, lib, init);
    obj.register_initializer(godot::init_wind);
    obj.register_terminator(godot::stop_wind);
    obj.set_minimum_library_initialization_level(godot::MODULE_INITIALIZATION_LEVEL_SCENE);
    return obj.init();
}
