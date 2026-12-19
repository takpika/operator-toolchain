// What Operator calls in llama.framework: llama.cpp's own chat server (templates, tool calls, reasoning, prompt cache),
// called inside the app. Nothing listens on a port.
#pragma once
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#pragma GCC visibility push(default)

typedef struct operator_llama operator_llama;

/// Loads the GGUF file at `path`. `options` is a JSON object: context, batch, ubatch (tokens), gpu (bool), threads,
/// cache_type_k, cache_type_v (ggml type names such as "q8_0"), state_folder. `progress` (0 to 1) may return false to give up.
/// Returns NULL on failure, with a message in `error` to free with operator_llama_string_free.
operator_llama * operator_llama_load(const char * path, const char * options, bool (*progress)(float, void *), void * user,
                                     char ** error);

/// A JSON object about the loaded model: name, n_ctx, n_ctx_train, vocab_bytes, chat_template_caps, ...
char * operator_llama_info(operator_llama * llama);

/// Writes what the model has read last (the text's tokens and the cache for them) to `name` in the `state_folder` given
/// when loading, or takes it up again from there: a request that begins with the same text reads only the rest. Both
/// give the number of tokens, 0 if it failed. Not while a request is answered. A state goes with the model file and
/// the options it was written with.
int operator_llama_save(operator_llama * llama, const char * name);
int operator_llama_restore(operator_llama * llama, const char * name);

/// Answers a Chat Completions request (JSON). Each chunk's JSON (or the whole reply's, without "stream") goes to
/// `chunk`, on the calling thread; an object with "error" ends it. `stop` (may be null) is asked often and true ends the answer.
void operator_llama_chat(operator_llama * llama, const char * request, void (*chunk)(const char *, void *),
                         bool (*stop)(void *), void * user);

/// Frees the model. No call may be running.
void operator_llama_free(operator_llama * llama);

/// What a GGUF file says about itself without loading it (JSON: architecture, name, context_length, chat_template,
/// file_type, ...); NULL when it is not a complete model file.
char * operator_llama_inspect(const char * path);

void operator_llama_string_free(char * string);

#pragma GCC visibility pop

#ifdef __cplusplus
}
#endif
