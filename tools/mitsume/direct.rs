// Copyright 2026 Mozkey contributors
// SPDX-License-Identifier: BSD-3-Clause

// Modified by Mozkey contributors: added direct scoring to mitsume-ggml.
// Mozc provides the paths. Only the vocabulary and shared character LM are needed.
pub struct DirectRuntime {
    vocab: Vocab,
    lm: LmHolder,
    rw: f32,
    rc: f32,
    backend: String,
}

impl DirectRuntime {
    pub const MODEL: &'static str = "mitsume-v1-nano";

    pub fn open(dir: &Path, opts: RuntimeOptions) -> Result<Self, String> {
        let read = |name: &str| std::fs::read(dir.join(name)).map_err(|e| e.to_string());
        let cfg: ModelConfig =
            serde_json::from_slice(&read("config.json")?).map_err(|e| e.to_string())?;
        if cfg.model != Self::MODEL || !opts.use_lm {
            return Err("expected Nano character LM".into());
        }
        let sc = cfg.lm.and_then(|lm| lm.shared).ok_or("missing shared LM")?;
        let chars: Vec<String> =
            serde_json::from_slice(&read("vocab.json")?).map_err(|e| e.to_string())?;
        // Vocab::from_chars reserves the first five IDs for special tokens.
        if chars.len() + 5 != sc.vocab_size as usize {
            return Err("vocabulary size mismatch".into());
        }
        let vocab = Vocab::from_chars(&chars);
        let st = SafetensorsFile::open(&dir.join("model.safetensors"))?;
        let model = GgmlCharLM::from_bundle(
            &sc,
            "lm.shared.",
            &st,
            sc.vocab_size,
            opts.lm_quant,
            opts.device,
            opts.n_threads,
        )?;
        let defaults = ThreeTierConfig::default();
        Ok(Self {
            vocab,
            backend: model.backend_name(),
            lm: LmHolder::Shared(model, opts.use_rev && sc.shared_bidir.unwrap_or(false)),
            rw: opts.rw.or(sc.weight).unwrap_or(defaults.rw),
            rc: opts.rc.or(sc.rev_ctx_weight).unwrap_or(defaults.rc),
        })
    }

    pub fn backend_name(&self) -> &str {
        &self.backend
    }

    pub fn score_surfaces(&mut self, ctx: &str, texts: &[&str]) -> Result<Vec<f32>, String> {
        if !(2..=8).contains(&texts.len()) {
            return Err("invalid batch".into());
        }
        if let LmHolder::Shared(model, _) = &mut self.lm {
            model.clear_cache();
        }
        let rw = self.rw;
        let rw = if ctx.is_empty() && rw > 0.0 {
            rw.max(0.55)
        } else {
            rw
        };
        let rc = self.rc;
        let lm = &mut self.lm;
        let vocab = &self.vocab;
        let fp = ExactForwardPlan::build(vocab, ctx, lm.max_context(), texts);
        let fwd = lm.eval_exact_forward(&fp)?;
        let n = texts.len();
        let (rev, context) = if lm.has_reverse() && (rw != 0.0 || rc != 0.0) {
            let rp = ExactReversePlan::build(vocab, ctx, lm.rev_max_context(), lm.rev_bos(), texts);
            lm.eval_exact_reverse(&rp)?
        } else {
            (vec![0.0; n], vec![0.0; n])
        };
        if fwd.len() != n || rev.len() != n || context.len() != n {
            return Err("bad lengths".into());
        }
        let scores: Vec<f32> = (0..n)
            .map(|i| fwd[i] + rw * rev[i] + rc * context[i])
            .collect();
        if !scores.iter().all(|x| x.is_finite()) {
            return Err("bad scores".into());
        }
        Ok(scores)
    }
}
