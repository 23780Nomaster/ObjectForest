#include "inference.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

#include "llama.h"

namespace of {
namespace {

// tokenize and APPEND into out; returns number of appended tokens or a negative error.
int32_t tokenize_raw(const llama_vocab* vocab, const std::string& text, std::vector<int32_t>& out) {
  if (text.empty()) return 0;
  int32_t n = llama_tokenize(vocab, text.data(), (int32_t)text.size(), nullptr, 0,
                             /*add_special=*/false, /*parse_special=*/false);
  if (n == std::numeric_limits<int32_t>::min()) return n;  // overflow
  if (n < 0) n = -n;  // tokens that would have been returned
  std::vector<int32_t> tmp((size_t)n);
  int32_t got = llama_tokenize(vocab, text.data(), (int32_t)text.size(), tmp.data(), n,
                               /*add_special=*/false, /*parse_special=*/false);
  if (got < 0) return got;
  out.insert(out.end(), tmp.begin(), tmp.begin() + got);
  return got;
}

}  // namespace

InferenceEngine::~InferenceEngine() {
  if (batch_) llama_batch_ext_free(static_cast<llama_batch_ext*>(batch_));
  if (ctx_) llama_free(static_cast<llama_context*>(ctx_));
  if (model_) llama_model_free(static_cast<llama_model*>(model_));
  if (model_ || ctx_) llama_backend_free();  // no-op without MPI, safe to call
}

bool InferenceEngine::load(const std::string& model_path, int beam_size, int threads,
                           std::string* err) {
  if (err) err->clear();
  auto fail = [&](const std::string& m) {
    if (err) *err = m;
    return false;
  };
  if (model_path.empty()) return fail("empty model path");
  beam_size_ = std::clamp(beam_size, 1, 8);
  threads_ = std::max(1, threads);

  llama_backend_init();

  llama_model_params mparams = llama_model_default_params();
  mparams.n_gpu_layers = 0;  // CPU-only
  auto* model = llama_model_load_from_file(model_path.c_str(), mparams);
  if (!model) return fail("failed to load model: " + model_path);
  model_ = model;
  vocab_ = llama_model_get_vocab(model);
  n_vocab_ = llama_vocab_n_tokens(static_cast<const llama_vocab*>(vocab_));

  llama_context_params cparams = llama_context_default_params();
  cparams.n_seq_max = (uint32_t)(2 * beam_size_) + 1;  // seq 0 = prompt cache, 1..B = beams, B+1..2B = staging
  cparams.n_threads = threads_;
  cparams.n_threads_batch = threads_;
  auto* ctx = llama_init_from_model(model, cparams);
  if (!ctx) {
    llama_model_free(model);
    model_ = nullptr;
    return fail("llama_init_from_model failed");
  }
  ctx_ = ctx;
  llama_set_n_threads(ctx, threads_, threads_);
  n_ctx_ = (int32_t)llama_n_ctx(ctx);
  batch_ = llama_batch_ext_init(ctx);
  if (!batch_) return fail("llama_batch_ext_init failed");

  // Special token IDs from the vocab when resolvable, else the spec values 0..5.
  const auto* vocab = static_cast<const llama_vocab*>(vocab_);
  auto find_id = [&](const char* text, int32_t fallback) {
    llama_token toks[4];
    int n = llama_tokenize(vocab, text, (int32_t)std::strlen(text), toks, 4,
                           /*add_special=*/false, /*parse_special=*/true);
    if (n == 1 && toks[0] >= 0 && toks[0] < n_vocab_) return toks[0];
    return fallback;
  };
  tok_pad_ = find_id("<|pad|>", 0);
  tok_eos_ = llama_vocab_eos(vocab);
  if (tok_eos_ == LLAMA_TOKEN_NULL) tok_eos_ = find_id("<|eos|>", 1);
  tok_ctx_ = find_id("<|ctx|>", 2);
  tok_py_ = find_id("<|py|>", 3);
  tok_out_ = find_id("<|out|>", 4);
  tok_unk_ = find_id("<|unk|>", 5);

  model_loaded_ = true;
  return true;
}

void InferenceEngine::reset() {
  if (!ctx_) return;
  llama_memory_clear(llama_get_memory(static_cast<llama_context*>(ctx_)), /*data=*/true);
  prompt_.clear();
}

std::vector<Candidate> InferenceEngine::query(const std::string& context, const std::string& pinyin,
                                              int top_k) {
  std::vector<Candidate> out;
  if (!model_loaded_ || top_k <= 0) return out;
  if (!prefill_prompt(context, pinyin)) {
    reset();  // KV state is unknown after a failed prefill; start fresh next query
    return out;
  }
  beam_search(top_k, std::min(max_new_tokens_, std::max(4, static_cast<int>(pinyin.size()) + 2)),
              &out);
  return out;
}

bool InferenceEngine::prefill_prompt(const std::string& context, const std::string& pinyin) {
  const auto* vocab = static_cast<const llama_vocab*>(vocab_);
  std::vector<int32_t> new_prompt;
  new_prompt.reserve(context.size() + pinyin.size() + 4);
  new_prompt.push_back(tok_ctx_);
  if (tokenize_raw(vocab, context, new_prompt) < 0) return false;
  new_prompt.push_back(tok_py_);
  if (tokenize_raw(vocab, pinyin, new_prompt) < 0) return false;

  // Leave room for max_new_tokens (32) plus margin.
  const int32_t max_prompt = n_ctx_ - 32 - 8;
  if ((int32_t)new_prompt.size() > max_prompt)
    new_prompt.erase(new_prompt.begin(), new_prompt.end() - (size_t)max_prompt);

  size_t lcp = 0;
  while (lcp < prompt_.size() && lcp < new_prompt.size() && prompt_[lcp] == new_prompt[lcp]) ++lcp;

  auto* ctx = static_cast<llama_context*>(ctx_);
  llama_memory_t mem = llama_get_memory(ctx);
  if (lcp < prompt_.size()) {
    if (!llama_memory_seq_rm(mem, 0, (llama_pos)lcp, -1)) {
      // Partial removal refused (rare): rebuild the whole cache.
      llama_memory_clear(mem, true);
      lcp = 0;
    }
  }

  // Decode only the delta tokens plus <|out|> in seq 0.
  std::vector<int32_t> delta(new_prompt.begin() + (ptrdiff_t)lcp, new_prompt.end());
  delta.push_back(tok_out_);
  auto* batch = static_cast<llama_batch_ext*>(batch_);
  llama_batch_ext_clear(batch);
  for (size_t i = 0; i < delta.size(); ++i) {
    int32_t idx = llama_batch_ext_add_token(batch, 0, delta[i]);
    if (idx < 0) return false;
    llama_pos pos = (llama_pos)(lcp + i);
    if (!llama_batch_ext_set_pos(batch, idx, &pos)) return false;
  }
  llama_batch_ext_set_output_logits(batch, (int32_t)delta.size() - 1, true);
  if (llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch) != 0) return false;

  prompt_ = std::move(new_prompt);
  prompt_.push_back(tok_out_);
  return true;
}

bool InferenceEngine::top_logprobs(const float* logits, int k,
                                   std::vector<std::pair<int32_t, double>>* out) const {
  out->clear();
  double max_l = -std::numeric_limits<double>::infinity();
  for (int32_t i = 0; i < n_vocab_; ++i) max_l = std::max(max_l, (double)logits[i]);
  std::vector<double> p((size_t)n_vocab_);
  double sum = 0.0;
  for (int32_t i = 0; i < n_vocab_; ++i) {
    double v = std::exp((double)logits[i] - max_l);
    p[(size_t)i] = v;
    sum += v;
  }
  const double log_sum = std::log(sum);
  const auto* vocab = static_cast<const llama_vocab*>(vocab_);
  auto blocked = [&](int32_t t) {
    // Allow EOG/EOS so beams can terminate cleanly!
    if (llama_vocab_is_eog(vocab, t) || t == tok_eos_) return false;
    if (llama_vocab_is_control(vocab, t)) return true;
    // Never emit structural specials.
    return t == tok_pad_ || t == tok_ctx_ || t == tok_py_ || t == tok_out_ || t == tok_unk_;
  };
  std::vector<int32_t> idx((size_t)n_vocab_);
  for (int32_t i = 0; i < n_vocab_; ++i) idx[(size_t)i] = i;
  std::partial_sort(idx.begin(), idx.begin() + std::min((size_t)k, idx.size()), idx.end(),
                    [&](int32_t a, int32_t b) { return p[(size_t)a] > p[(size_t)b]; });
  for (size_t i = 0; i < idx.size() && (int)out->size() < k; ++i) {
    int32_t t = idx[i];
    if (blocked(t)) continue;
    out->emplace_back(t, std::log(p[(size_t)t]) - log_sum);
  }
  return !out->empty();
}

std::string InferenceEngine::detokenize(const std::vector<int32_t>& tokens) const {
  std::string out;
  char buf[64];
  for (int32_t t : tokens) {
    int32_t n = llama_token_to_piece(static_cast<const llama_vocab*>(vocab_), t, buf,
                                     sizeof(buf), 0, /*special=*/false);
    if (n > 0) out.append(buf, (size_t)n);
  }
  return out;
}

bool InferenceEngine::valid_utf8(std::string_view s) {
  size_t i = 0;
  while (i < s.size()) {
    unsigned char c = (unsigned char)s[i];
    size_t len;
    uint32_t cp;
    if (c < 0x80) {
      ++i;
      continue;
    } else if ((c & 0xE0) == 0xC0) {
      len = 2;
      cp = c & 0x1F;
    } else if ((c & 0xF0) == 0xE0) {
      len = 3;
      cp = c & 0x0F;
    } else if ((c & 0xF8) == 0xF0) {
      len = 4;
      cp = c & 0x07;
    } else {
      return false;
    }
    if (i + len > s.size()) return false;
    for (size_t j = 1; j < len; ++j) {
      unsigned char cc = (unsigned char)s[i + j];
      if ((cc & 0xC0) != 0x80) return false;
      cp = (cp << 6) | (cc & 0x3F);
    }
    if ((len == 2 && cp < 0x80) || (len == 3 && cp < 0x800) || (len == 4 && cp < 0x10000) ||
        (cp >= 0xD800 && cp <= 0xDFFF) || cp > 0x10FFFF)
      return false;
    i += len;
  }
  return true;
}

void InferenceEngine::beam_search(int top_k, int max_new_tokens, std::vector<Candidate>* out) {
  auto* ctx = static_cast<llama_context*>(ctx_);
  const auto* vocab = static_cast<const llama_vocab*>(vocab_);
  llama_memory_t mem = llama_get_memory(ctx);
  const int32_t n_prompt = (int32_t)prompt_.size();

  // Fork the cached prompt (seq 0) into beam sequences 1..beam_size.
  for (int i = 1; i <= beam_size_; ++i) llama_memory_seq_cp(mem, 0, i, 0, -1);

  // Step 0 logits come from the <|out|> prefill output.
  std::vector<std::pair<int32_t, double>> top;
  if (!top_logprobs(llama_get_logits_ith(ctx, -1), 2 * beam_size_, &top)) {
    llama_memory_seq_keep(mem, 0);
    return;
  }

  struct Beam {
    std::vector<int32_t> tokens;
    double logprob;
    int seq_id;
  };
  std::vector<Beam> beams;
  for (size_t i = 0; i < top.size() && (int)beams.size() < beam_size_; ++i) {
    if (llama_vocab_is_eog(vocab, top[i].first) || top[i].first == tok_eos_) continue;  // empty
    beams.push_back({{top[i].first}, top[i].second, (int)beams.size() + 1});
  }

  std::vector<Candidate> cands;
  auto* batch = static_cast<llama_batch_ext*>(batch_);
  for (int step = 1; step < max_new_tokens && !beams.empty(); ++step) {
    // Decode the latest token of every active beam in one batch.
    llama_batch_ext_clear(batch);
    bool ok = true;
    for (int i = 0; i < (int)beams.size(); ++i) {
      int32_t idx = llama_batch_ext_add_token(batch, beams[i].seq_id, beams[i].tokens.back());
      if (idx < 0) {
        ok = false;
        break;
      }
      llama_pos pos = n_prompt + (llama_pos)beams[i].tokens.size() - 1;
      ok = llama_batch_ext_set_pos(batch, idx, &pos);
      llama_batch_ext_set_output_logits(batch, idx, true);
    }
    if (!ok) break;
    int rc = llama_process(ctx, LLAMA_PROCESS_TYPE_DECODE, batch);
    if (rc != 0) break;  // 1 = no KV slot, 2 = aborted, <0 = error: keep partial beams

    struct Cand {
      int beam;
      int32_t tok;
      double score;
    };
    std::vector<Cand> all;
    for (int i = 0; i < (int)beams.size(); ++i) {
      const float* logits = llama_get_logits_ith(ctx, (int32_t)i);  // rows in batch order
      if (!logits) continue;
      std::vector<std::pair<int32_t, double>> topb;
      if (!top_logprobs(logits, 2 * beam_size_, &topb)) continue;
      for (const auto& [tok, logp] : topb) all.push_back({i, tok, beams[i].logprob + logp});
    }
    std::sort(all.begin(), all.end(),
              [](const Cand& a, const Cand& b) { return a.score > b.score; });

    // Select surviving expansions, preserving exact KV cache ancestry via seq_cp.
    std::vector<Beam> next;
    std::vector<int> src_seqs;
    for (const Cand& c : all) {
      if ((int)next.size() >= beam_size_) break;
      if (llama_vocab_is_eog(vocab, c.tok) || c.tok == tok_eos_) {
        std::string text = detokenize(beams[c.beam].tokens);
        if (valid_utf8(text) && !text.empty())
          cands.push_back({std::move(text), c.score / (double)beams[c.beam].tokens.size(), "neural", true});
        continue;
      }
      // Compact beam search: drop expansions that duplicate an already-chosen sequence.
      bool dup = false;
      for (const Beam& b : next) {
        if (b.tokens.size() != beams[c.beam].tokens.size() + 1) continue;
        if (b.tokens.back() == c.tok &&
            std::equal(beams[c.beam].tokens.begin(), beams[c.beam].tokens.end(),
                       b.tokens.begin())) {
          dup = true;
          break;
        }
      }
      if (dup) continue;
      Beam nb;
      nb.tokens = beams[c.beam].tokens;
      nb.tokens.push_back(c.tok);
      nb.logprob = c.score;
      nb.seq_id = 0;  // assigned below
      next.push_back(std::move(nb));
      src_seqs.push_back(beams[c.beam].seq_id);
    }

    // Safely remap KV cache sequences using unused scratch slots when needed.
    // Assign each surviving beam to a slot in 1..beam_size_, copying from parent seq.
    if (!next.empty()) {
      std::vector<int> keep_order(next.size());
      // Use a temporary mapping: copy parent seqs into a staging area in [beam_size_+1 .. 2*beam_size_]
      // so we never clobber a parent seq before another child reads it.
      for (size_t i = 0; i < next.size(); ++i) {
        int tmp_seq = beam_size_ + 1 + (int)i;
        llama_memory_seq_rm(mem, tmp_seq, 0, -1);
        llama_memory_seq_cp(mem, src_seqs[i], tmp_seq, 0, -1);
      }
      for (int s = 1; s <= beam_size_; ++s) llama_memory_seq_rm(mem, s, 0, -1);
      for (size_t i = 0; i < next.size(); ++i) {
        int tmp_seq = beam_size_ + 1 + (int)i;
        int dst_seq = (int)i + 1;
        llama_memory_seq_cp(mem, tmp_seq, dst_seq, 0, -1);
        llama_memory_seq_rm(mem, tmp_seq, 0, -1);
        next[i].seq_id = dst_seq;
      }
    }
    beams = std::move(next);
  }

  // Beams still active at the token cap are truncated candidates.
  for (const Beam& b : beams) {
    std::string text = detokenize(b.tokens);
    if (valid_utf8(text) && !text.empty())
      cands.push_back({std::move(text), b.logprob / (double)b.tokens.size(), "neural", false});
  }

  llama_memory_seq_keep(mem, 0);  // drop beam sequences, keep the cached prompt

  // Dedup by text (best score first), then rank.
  std::sort(cands.begin(), cands.end(), [](const Candidate& a, const Candidate& b) {
    if (a.text != b.text) return a.text < b.text;
    return a.score > b.score;
  });
  cands.erase(std::unique(cands.begin(), cands.end(),
                          [](const Candidate& a, const Candidate& b) { return a.text == b.text; }),
              cands.end());
  std::sort(cands.begin(), cands.end(),
            [](const Candidate& a, const Candidate& b) { return a.score > b.score; });
  if ((int)cands.size() > top_k) cands.resize((size_t)top_k);
  *out = std::move(cands);
}

}  // namespace of
