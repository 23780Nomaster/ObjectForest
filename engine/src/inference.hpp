#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "protocol.hpp"

namespace of {

// CPU-only GGUF inference (SPEC.md section 6): KV-cache prefix reuse + compact
// beam search over prompt "<|ctx|>{context}<|py|>{pinyin}<|out|>".
// Not thread-safe: callers must serialize access (the daemon does).
class InferenceEngine {
 public:
  InferenceEngine() = default;
  ~InferenceEngine();
  InferenceEngine(const InferenceEngine&) = delete;
  InferenceEngine& operator=(const InferenceEngine&) = delete;

  // On failure sets *err and leaves loaded() == false (daemon serves lexicon + user dict only).
  bool load(const std::string& model_path, int beam_size, int threads, std::string* err = nullptr);
  bool loaded() const { return model_loaded_; }
  int beam_size() const { return beam_size_; }

  // Beams over the prompt above; candidates have source "neural", score = avg log-prob.
  std::vector<Candidate> query(const std::string& context, const std::string& pinyin, int top_k);

  // Clears the cached prompt and the whole KV memory.
  void reset();

 private:
  struct Beam {
    std::vector<int32_t> tokens;  // llama_token == int32_t
    double logprob = 0.0;
  };

  bool prefill_prompt(const std::string& context, const std::string& pinyin);
  void beam_search(int top_k, int max_new_tokens, std::vector<Candidate>* out);
  bool top_logprobs(const float* logits, int k,
                    std::vector<std::pair<int32_t, double>>* out) const;
  std::string detokenize(const std::vector<int32_t>& tokens) const;
  static bool valid_utf8(std::string_view s);

  void* model_ = nullptr;    // llama_model*
  void* ctx_ = nullptr;      // llama_context*
  void* batch_ = nullptr;    // llama_batch_ext*
  const void* vocab_ = nullptr;  // llama_vocab*
  int32_t n_vocab_ = 0;
  int32_t n_ctx_ = 0;
  int beam_size_ = 4;
  int max_new_tokens_ = 32;
  int threads_ = 4;
  bool model_loaded_ = false;

  int32_t tok_pad_ = 0, tok_eos_ = 1, tok_ctx_ = 2, tok_py_ = 3, tok_out_ = 4, tok_unk_ = 5;
  std::vector<int32_t> prompt_;  // cached prompt tokens, including trailing <|out|>
};

}  // namespace of
