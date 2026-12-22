#include "operator_llama.h"

#include "arg.h"
#include "common.h"
#include "ggml.h"
#include "gguf.h"
#include "json.h"
#include "llama.h"
#include "log.h"
#include "server-context.h"
#include "server-http.h"

#include <cstring>
#include <mutex>
#include <string>
#include <thread>

namespace {

char * copy(const std::string & text) { return strdup(text.c_str()); }

std::string dump(const json & value) { return value.dump_safe(); }

// llama.cpp reports why a model cannot be loaded only in its log: the last error lines are kept for the app.
std::mutex log_lock;
std::string log_errors;

void log_callback(ggml_log_level level, const char * text, void *) {
    if (level < GGML_LOG_LEVEL_WARN || level == GGML_LOG_LEVEL_CONT) return;
    fputs(text, stderr);
    if (level != GGML_LOG_LEVEL_ERROR) return;
    std::lock_guard<std::mutex> guard(log_lock);
    log_errors += text;
    if (log_errors.size() > 2000) log_errors.erase(0, log_errors.size() - 2000);
}

std::string take_errors() {
    std::lock_guard<std::mutex> guard(log_lock);
    std::string errors;
    errors.swap(log_errors);
    return errors;
}

struct progress_target {
    bool (*call)(float, void *);
    void * user;
};

ggml_type cache_type(const json & options, const char * key) {
    const std::string name = options.value(key, std::string("f16"));
    for (int i = 0; i < GGML_TYPE_COUNT; i++) {
        const char * known = ggml_type_name((ggml_type) i);
        if (known && name == known) return (ggml_type) i;
    }
    throw std::invalid_argument("unknown cache type " + name);
}

} // namespace

struct operator_llama {
    common_params params;
    server_context server;
    std::unique_ptr<server_routes> routes;
    std::thread loop;

    ~operator_llama() {
        if (loop.joinable()) {
            server.terminate();
            loop.join();
        }
    }
};

operator_llama * operator_llama_load(const char * path, const char * options_text, bool (*progress)(float, void *), void * user,
                                     char ** error) {
    static std::once_flag once;
    std::call_once(once, [] {
        llama_backend_init();
        llama_log_set(log_callback, nullptr);
        common_log_set_verbosity_thold(LOG_LEVEL_WARN);
    });
    take_errors();
    try {
        const json options = json::parse(options_text);
        auto llama = std::make_unique<operator_llama>();
        auto & params = llama->params;
        params.model.path = path;
        params.n_ctx = options.value("context", 8192);
        params.n_batch = options.value("batch", 512);
        params.n_ubatch = options.value("ubatch", 512);
        params.n_gpu_layers = options.value("gpu", true) ? 999 : 0;
        params.fit_params = false;  // the app chooses the context for the device's memory
        params.n_parallel = 1;
        params.cache_type_k = cache_type(options, "cache_type_k");
        params.cache_type_v = cache_type(options, "cache_type_v");
        params.cache_ram_mib = 0;  // the one conversation in the context is the cache
        params.cache_idle_slots = false;
        params.n_ctx_checkpoints = 4;
        params.sse_ping_interval = -1;
        params.endpoint_slots = false;
        if (const std::string folder = options.value("state_folder", ""); !folder.empty()) params.slot_save_path = folder + "/";
        params.ui = false;
        params.cpuparams.n_threads = options.value("threads", 4);
        params.cpuparams_batch.n_threads = params.cpuparams.n_threads;
        progress_target target{progress, user};
        if (progress) {
            params.load_progress_callback = [](float value, void * data) {
                auto * target = static_cast<progress_target *>(data);
                return target->call(value, target->user);
            };
            params.load_progress_callback_user_data = &target;
        }
        llama->routes = std::make_unique<server_routes>(params, llama->server);
        if (!llama->server.load_model(params)) {
            *error = copy(take_errors());
            return nullptr;
        }
        params.load_progress_callback = nullptr;
        params.load_progress_callback_user_data = nullptr;
        llama->routes->update_meta(llama->server);
        llama->loop = std::thread([raw = llama.get()] { raw->server.start_loop(); });
        return llama.release();
    } catch (const std::exception & exception) {
        *error = copy(std::string(exception.what()) + "\n" + take_errors());
        return nullptr;
    }
}

char * operator_llama_info(operator_llama * llama) {
    const auto meta = llama->server.get_meta();
    return copy(dump({
        {"name", meta.model_name},
        {"n_ctx", meta.slot_n_ctx},
        {"n_ctx_train", meta.model_n_ctx_train},
        {"size", meta.model_size},
        {"parameters", meta.model_n_params},
        {"file_type", meta.model_ftype},
        {"chat_template_caps", meta.chat_template_caps},
    }));
}

void operator_llama_chat(operator_llama * llama, const char * request, void (*chunk)(const char *, void *),
                         bool (*stop)(void *), void * user) {
    const auto fail = [&](const std::string & message) {
        chunk(dump({{"error", {{"message", message}, {"code", 500}}}}).c_str(), user);
    };
    const std::function<bool()> should_stop = [&] { return stop && stop(user); };
    server_http_req req{{}, {}, "/v1/chat/completions", "", request, {}, should_stop};
    // Server-sent events back to their JSON.
    const auto deliver = [&](const std::string & events) {
        size_t at = 0;
        while ((at = events.find("data: ", at)) != std::string::npos) {
            at += 6;
            const size_t end = std::min(events.find("\n\n", at), events.size());
            const std::string event = events.substr(at, end - at);
            if (event != "[DONE]") chunk(event.c_str(), user);
            at = end;
        }
    };
    try {
        const auto res = llama->routes->post_chat_completions(req);
        if (!res->is_stream()) {
            if (!res->data.empty()) chunk(res->data.c_str(), user);
            res->on_complete();
            return;
        }
        while (true) {
            std::string events;
            const bool more = res->next(events);
            if (!events.empty()) deliver(events);
            if (!more) break;
        }
        res->on_complete();
    } catch (const std::exception & exception) {
        fail(exception.what());
    }
}

static int state_action(operator_llama * llama, const char * action, const char * name) {
    const std::function<bool()> never = [] { return false; };
    server_http_req req{{{"id_slot", "0"}, {"action", action}}, {}, "/slots/0", "", json{{"filename", name}}.dump(), {}, never};
    try {
        const auto res = llama->routes->post_slots(req);
        const json result = json::parse(res->data);
        res->on_complete();
        if (result.contains("error")) return 0;
        return result.value(std::string(action) == "save" ? "n_saved" : "n_restored", 0);
    } catch (const std::exception &) {
        return 0;
    }
}

int operator_llama_save(operator_llama * llama, const char * name) { return state_action(llama, "save", name); }
int operator_llama_restore(operator_llama * llama, const char * name) { return state_action(llama, "restore", name); }

void operator_llama_free(operator_llama * llama) { delete llama; }

char * operator_llama_inspect(const char * path) {
    gguf_init_params params{/* no_alloc */ true, /* ctx */ nullptr};
    gguf_context * gguf = gguf_init_from_file(path, params);
    if (!gguf) return nullptr;
    const auto text = [&](const std::string & key) -> std::string {
        const auto id = gguf_find_key(gguf, key.c_str());
        return id >= 0 && gguf_get_kv_type(gguf, id) == GGUF_TYPE_STRING ? gguf_get_val_str(gguf, id) : "";
    };
    const auto number = [&](const std::string & key) -> int64_t {
        const auto id = gguf_find_key(gguf, key.c_str());
        if (id < 0) return 0;
        switch (gguf_get_kv_type(gguf, id)) {
            case GGUF_TYPE_UINT32: return gguf_get_val_u32(gguf, id);
            case GGUF_TYPE_INT32: return gguf_get_val_i32(gguf, id);
            case GGUF_TYPE_UINT64: return (int64_t) gguf_get_val_u64(gguf, id);
            case GGUF_TYPE_INT64: return gguf_get_val_i64(gguf, id);
            default: return 0;
        }
    };
    const std::string architecture = text("general.architecture");
    // Where the tensors end: a file still being copied or downloaded is shorter.
    uint64_t end = gguf_get_data_offset(gguf);
    for (int64_t i = 0; i < gguf_get_n_tensors(gguf); i++) {
        end = std::max<uint64_t>(end, gguf_get_data_offset(gguf) + gguf_get_tensor_offset(gguf, i) + gguf_get_tensor_size(gguf, i));
    }
    const std::string prefix = architecture + ".";
    const json info = {
        {"architecture", architecture},
        {"type", text("general.type")},
        {"name", text("general.name")},
        {"chat_template", text("tokenizer.chat_template")},
        {"context_length", number(prefix + "context_length")},
        {"blocks", number(prefix + "block_count")},
        {"loops", number(prefix + "num_loops")},
        {"embedding_length", number(prefix + "embedding_length")},
        {"heads", number(prefix + "attention.head_count")},
        {"kv_heads", number(prefix + "attention.head_count_kv")},
        {"key_length", number(prefix + "attention.key_length")},
        {"value_length", number(prefix + "attention.value_length")},
        {"tensors", gguf_get_n_tensors(gguf)},
        {"file_type", number("general.file_type")},
        {"split_count", number("split.count")},
        {"size", end},
    };
    gguf_free(gguf);
    return copy(dump(info));
}

void operator_llama_string_free(char * string) { free(string); }
